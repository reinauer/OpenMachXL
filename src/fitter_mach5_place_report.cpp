#include "banner.hpp"
#include "fitter_mach5_report.hpp"
#include <algorithm>
#include <map>

namespace machxl {
namespace {
using Kind                      = Mach5ReportSignal::Kind;
constexpr unsigned cells        = Mach5DeviceLayout::cells_per_block;
constexpr unsigned blocks_each  = Mach5DeviceLayout::blocks_per_segment;
constexpr unsigned array_inputs = Mach5DeviceLayout::inputs_per_block;
constexpr unsigned cluster_size = Mach5DeviceLayout::terms_per_cluster;
const std::string bar(75, '=');
const std::string dash(75, '-');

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
std::string digits(unsigned value, std::size_t width)
{
    const auto text = std::to_string(value);
    return text.size() >= width ? text : std::string(width - text.size(), '0') + text;
}
std::string block_name(unsigned block)
{
    return std::to_string(block / blocks_each) + char('A' + block % blocks_each);
}
// "=> 100%", or "=>  n/a" of nothing.
std::string share(unsigned long used, unsigned long available)
{
    return "=> " + (available ? right(used * 100 / available, 3) + "%" : std::string(" n/a"));
}

class PlaceReport
{
   public:
    explicit PlaceReport(const Mach5ReportData& data) : data_(data), layout_(*data.layout)
    {
        const auto blocks = layout_.blocks();
        cell_signal_.assign(std::size_t(blocks) * cells, -1);
        pad_signal_.assign(std::size_t(blocks) * cells, -1);
        for (std::size_t n = 0; n < data_.signals.size(); ++n) {
            const auto& signal = data_.signals[n];
            if (signal.kind != Kind::Input && signal.cell >= 0)
                cell_signal_[std::size_t(signal.cell)] = int(n);
            if (signal.pad >= 0)
                pad_signal_[std::size_t(signal.pad)] = int(n);
            if (signal.pin)
                pin_signal_[signal.pin] = int(n);
        }
        for (unsigned segment = 0; segment < data_.lines.size(); ++segment)
            for (const auto& line : data_.lines[segment])
                lines_[{segment, line.number}] = &line;
        for (const auto& line : data_.long_line_list)
            long_lines_[line.number] = &line;
    }

    std::string text()
    {
        summary();
        fan_out();
        pins();
        for (unsigned b = 0; b < layout_.blocks(); ++b)
            if (in_use(b)) {
                clusters(b);
                controls(b);
                fan_in(b);
            }
        for (unsigned segment = 0; segment < layout_.segments; ++segment)
            if (!data_.lines[segment].empty())
                segment_lines(segment);
        if (!data_.long_line_list.empty())
            long_lines();
        return out_;
    }

   private:
    const Mach5ReportData& data_;
    const Mach5DeviceLayout& layout_;
    std::string out_;
    std::vector<int> cell_signal_, pad_signal_;  // [16 * block + place]
    std::map<unsigned, int> pin_signal_;
    std::map<std::pair<unsigned, unsigned>, const Mach5ReportData::Line*> lines_;  // (segment, line)
    std::map<unsigned, const Mach5ReportData::LongLine*> long_lines_;

    void line(const std::string& text = {})
    {
        out_ += text;
        while (!out_.empty() && out_.back() == ' ')
            out_.pop_back();
        out_ += '\n';
    }
    void title(const std::string& text)
    {
        line(bar);
        line("\t" + text);
        line(bar);
    }
    const Mach5ReportSignal& signal(int number) const { return data_.signals[std::size_t(number)]; }
    int input(unsigned block, unsigned number) const
    {
        return data_.array_inputs[std::size_t(block) * array_inputs + number];
    }
    unsigned inputs_used(unsigned block) const
    {
        unsigned used = 0;
        for (unsigned i = 0; i < array_inputs; ++i)
            used += input(block, i) >= 0;
        return used;
    }
    unsigned count(const std::vector<int>& places, unsigned block) const
    {
        unsigned used = 0;
        for (unsigned n = 0; n < cells; ++n)
            used += places[std::size_t(block) * cells + n] >= 0;
        return used;
    }
    bool in_use(unsigned block) const
    {
        return count(cell_signal_, block) || count(pad_signal_, block) || inputs_used(block);
    }
    static const char* type(const Mach5ReportSignal& signal)
    {
        if (signal.kind == Kind::Input)
            return signal.clock_pin >= 0 ? "CLK" : "INP";
        return !signal.pin ? "NOD" : signal.output_enable && signal.pad_read ? " IO" : "OUT";
    }
    std::string cell_name(unsigned cell) const { return block_name(cell / cells) + "-" + digits(cell % cells, 2); }
    // The source element that a line or a local array input takes a signal
    // from: 0 its macrocell, 1 its pad, 2 its clock pin.
    std::string source(int number, int kind) const
    {
        const auto& from = signal(number);
        if (kind == 0 && from.cell >= 0)
            return "Mcell " + cell_name(unsigned(from.cell));
        // A buried signal is read from the pad of its macrocell too.
        if (!from.pin)
            return "Pad   " + cell_name(unsigned(from.cell));
        return std::string(kind == 2 ? "Clk" : "IO") + " Pin " + right(layout_.pin_name(from.pin), 4);
    }

    void summary()
    {
        out_ = program_banner("MACHFITR", "\n") + "\n";
        if (!data_.timestamp.empty())
            line("Date : " + data_.timestamp);
        line(bar);
        line(data_.part_number + " Design [" + data_.name + "]");
        line();
        line("* Placement Completion");
        line();
        line(" +- Block                       +------- IO Pins Available");
        line(" |    +- Macrocells Available   |    +-- IO Pins Used");
        line(" |    |    +- Signals to Place  |    |             +----- Logic Array Inputs");
        line(" |    |    |    +- Placed       |    |             |   +- Array Inputs Used");
        line("_|____|____|____|_______________|____|_____________|___|________________");
        for (unsigned b = 0; b < layout_.blocks(); ++b) {
            unsigned bonded = 0;
            for (unsigned pad = 0; pad < cells; ++pad)
                bonded += layout_.pad_pin(b, pad) != 0;
            const auto placed = count(cell_signal_, b);
            line(block_name(b) + " | " + right(cells, 2) + " | " + right(placed, 2) + " | " + right(placed, 2) + " " +
                 share(placed, placed) + " | " + right(bonded, 5) + " | " + right(count(pad_signal_, b), 2) + " " +
                 share(count(pad_signal_, b), bonded) + " | " + right(array_inputs, 3) + " | " +
                 right(inputs_used(b), 2) + " " + share(inputs_used(b), array_inputs));
        }
        line("---|----|----|------------|-------|------------|-----|------------------");
        line();
        unsigned long inputs = 0, clocks = 0;
        for (const auto& entry : data_.signals) {
            inputs += entry.kind == Kind::Input && entry.pin;
            clocks += entry.clock_pin >= 0;
        }
        line("* Input/Clock Signal count: " + right(inputs, 3) + " -> placed: " + right(inputs, 3) + " = " +
             (inputs ? "100%" : "n/a"));
        line();
        line("                              Available   Used");
        line(std::string(65, '-'));
        const auto row = [&](const std::string& what, unsigned long available, unsigned long used) {
            line("\t" + left(what, 22) + ":" + right(available, 4) + right(used, 9) + "    " + share(used, available));
        };
        row("Clock/Input Pins", 4, clocks);
        for (unsigned segment = 0; segment < layout_.segments; ++segment)
            row("Segment " + std::to_string(segment) + " Lines", Mach5DeviceLayout::segment_lines,
                data_.lines[segment].size());
        row("Segment Interconnect", layout_.lines, data_.long_line_list.size());
        line();
        line("* Routing Completion: 100%");
    }

    void fan_out()
    {
        title("Signal Fanout Table");
        line("  +- Signal Number");
        line("  |                +- Block Location ('+' for clock pins)");
        line("  |                |  +- Sig Type");
        line("  |                |  |     +- Signal-to-Pin Assignment");
        line("  |  Signal Name   |  |     |          Fanout to Logic Blocks");
        line("__|________________|__|_____|______________________________________________");
        for (std::size_t n = 0; n < data_.signals.size(); ++n) {
            const auto& entry = data_.signals[n];
            const int place   = entry.kind == Kind::Input ? entry.pad : entry.cell;
            std::string row   = right(n + 1, 3) + "|" + left(entry.name, 14) + "|" +
                              (place < 0 ? std::string(" +") : block_name(unsigned(place) / cells)) + "|" +
                              type(entry) + "|" + right(entry.pin ? layout_.pin_name(entry.pin) : "N/A", 5) + "|=>";
            for (unsigned b = 0; b < layout_.blocks(); ++b) {
                bool reads = false;
                for (unsigned i = 0; i < array_inputs && !reads; ++i)
                    reads = input(b, i) == int(n);
                if (b % blocks_each == 0)
                    row += ' ';
                row += reads ? char('A' + b % blocks_each) : '.';
            }
            line(row);
        }
        line(dash);
    }

    void pins()
    {
        title("< " + data_.part_number + " Device Pin Assignments >");
        line("    +- Device Pin No");
        line("    |     +- Pin Type");
        line("    |     |           Signal Fixed (*)-+");
        line("    |     |            Signal Name     |");
        line("____|_____|____________________________|___________________________________");
        for (unsigned p = 1; p <= layout_.pins; ++p) {
            const auto pin = layout_.pin(p);
            std::string kind, place, name = "- ";
            switch (pin.kind) {
            case Mach5PinKind::Io:
                kind  = " I_O";
                place = block_name(pin.block) + digits(pin.pad, 2);
                break;
            case Mach5PinKind::Clock:
                kind = "CkIn";
                break;
            case Mach5PinKind::Ground:
                kind = " GND";
                break;
            case Mach5PinKind::Supply:
                kind = " Vcc";
                break;
            case Mach5PinKind::Jtag:
                kind = "JTAG";
                break;
            case Mach5PinKind::Unconnected:
                kind = " N/C";
                break;
            }
            const auto found = pin_signal_.find(p);
            if (pin.kind != Mach5PinKind::Io && pin.kind != Mach5PinKind::Clock)
                name = pin.kind == Mach5PinKind::Unconnected ? "- " : "(pwr/test) ";
            else if (found != pin_signal_.end())
                name = signal(found->second).name;
            line(right(layout_.pin_name(p), 5) + " | " + kind + " |" + left(place, 4) + "|" + right(name, 18) + " |" +
                 (found != pin_signal_.end() && signal(found->second).assigned ? "*" : " ") + "|");
        }
        line(dash);
    }

    void clusters(unsigned b)
    {
        title("< Block [" + block_name(b) + "] >\tMacrocell (MCell) Cluster Assignments");
        line(" + Macrocell Number");
        line(" | PT Requirements------ Logic  XOR+  +--- Macrocell PT Cluster Size");
        line(" |        Sig Type-+         |     |  |    Cluster to Mcell Assignment");
        line(" |  Signal Name    |         |     |  |      |");
        line("_|_________________|_________|_____|__|______|_____________________________");
        for (unsigned cell = 0; cell < cells; ++cell) {
            const int number = cell_signal_[std::size_t(b) * cells + cell];
            const int owner  = data_.clusters[std::size_t(b) * cells + cell];
            std::string row  = right(cell, 2) + "|";
            if (number >= 0) {
                const auto& entry = signal(number);
                row += right(entry.name, 14) + "|" + type(entry) + "|" +
                       (entry.xor_terms ? right(entry.terms - entry.xor_terms, 6) + " :+: " + right(entry.xor_terms, 1)
                                        : right(entry.terms, 6) + "      ");
            } else {
                row += std::string(14, ' ') + "| ? |" + std::string(12, ' ');
            }
            row +=
                "| " + std::to_string(cluster_size) +
                (owner >= 0 && signal(owner).cell >= 0 ? " to [" + right(unsigned(signal(owner).cell) % cells, 2) + "]"
                                                       : std::string(" free"));
            line(row);
        }
        line(dash);
    }

    // The clock pins of the clock lines of a block, and the control terms
    // and the clock line of each macrocell that has any.
    void controls(unsigned b)
    {
        std::vector<std::string> rows;
        for (unsigned selector = 0; selector < 3; ++selector) {
            const int number = data_.pin_clocks[std::size_t(b) * 3 + selector];
            if (number >= 0)
                rows.push_back(
                    left(selector < 2 ? " Clock Line " + std::to_string(selector) : " Clock Lines 2 and 3", 21) + ": " +
                    signal(number).name + " (" + source(number, 2) + ")");
        }
        const auto term = [](const char* name, int number) {
            return left(number < 0 ? std::string("-") : name + std::to_string(number), 7);
        };
        std::vector<std::string> served;
        for (unsigned cell = 0; cell < cells; ++cell) {
            const int number = cell_signal_[std::size_t(b) * cells + cell];
            if (number < 0)
                continue;
            const auto& entry = signal(number);
            if (entry.clock_line < 0 && entry.clock_term < 0 && entry.enable_term < 0 && entry.latch_term < 0 &&
                entry.set_reset < 0 && entry.output_term < 0)
                continue;
            const auto clock = entry.clock_line >= 0   ? "Line " + std::to_string(entry.clock_line)
                               : entry.clock_term >= 0 ? "CK" + std::to_string(entry.clock_term)
                               : entry.latch_term >= 0 ? std::string("RI2")
                                                       : std::string("-");
            served.push_back(right(cell, 2) + "|" + right(entry.name, 14) + "|" + type(entry) + "| " + left(clock, 7) +
                             "| " + term("CK", entry.enable_term) + "| " + term("RI", entry.set_reset) + "| " +
                             term("OE", entry.output_term));
        }
        if (rows.empty() && served.empty())
            return;
        title("< Block [" + block_name(b) + "] >\tClock Lines and Control Terms");
        for (const auto& row : rows)
            line(row);
        if (!served.empty()) {
            line(" + Macrocell Number");
            line(" |        Sig Type-+    +- Clock Line, or Clock or Latch Enable Term");
            line(" |                 |    |        +- Clock Enable Term");
            line(" |                 |    |        |        +- Set or Reset Term");
            line(" |  Signal Name    |    |        |        |        +- Output Enable Term");
            line("_|_________________|____|________|________|________|_______________________");
            for (const auto& row : served)
                line(row);
        }
        line(dash);
    }

    // The way of a signal to an array input: the line that the input
    // reads, and the lines before it up to the source.
    void fan_in(unsigned b)
    {
        title("< Block [" + block_name(b) + "] >\tLogic Array Fan-in");
        line();
        line("  +- Array Input No.");
        line("  |          Signal       Source     Line of the Segment, or Local");
        line("--|--|-----------------------------|---------------------------------------");
        for (unsigned i = 0; i < array_inputs; ++i) {
            const int number = input(b, i);
            std::string row  = "Mux" + digits(i, 2) + "|";
            if (number < 0) {
                line(row + right("...", 15) + right("...", 12) + "  |");
                continue;
            }
            const int read = data_.input_lines[std::size_t(b) * array_inputs + i];
            int kind       = i < cells ? 0 : 1;
            std::string way;
            if (read < 0) {
                way = "Local";
            } else {
                way              = "Line " + digits(unsigned(read), 3);
                const auto found = lines_.find({b / blocks_each, unsigned(read)});
                if (found != lines_.end()) {
                    const auto* from = found->second;
                    if (from->long_line >= 0) {
                        way += " <= Long " + digits(unsigned(from->long_line), 3);
                        const auto drive = long_lines_.find(unsigned(from->long_line));
                        if (drive != long_lines_.end()) {
                            way += " <= Segment " + std::to_string(drive->second->segment) + " Line " +
                                   digits(drive->second->line, 3);
                            const auto origin = lines_.find({drive->second->segment, drive->second->line});
                            from              = origin == lines_.end() ? nullptr : origin->second;
                        }
                    }
                    if (from && from->source >= 0)
                        kind = from->source;
                }
            }
            line(row + right(signal(number).name, 15) + "  " + source(number, kind) + " | " + way);
        }
        line(dash);
    }

    void segment_lines(unsigned segment)
    {
        title("< Segment [" + std::to_string(segment) + "] >\tBlock Interconnect Lines");
        line();
        line("  +- Line No.");
        line("  |          Signal    Driven by     Read by Array Inputs and Lines");
        line("--|--|-----------------------------|---------------------------------------");
        for (const auto& entry : data_.lines[segment]) {
            std::string row = "Ln" + digits(entry.number, 3) + "|" + right(signal(entry.signal).name, 15) + "  " +
                              (entry.source >= 0 ? source(entry.signal, entry.source)
                                                 : "   Long " + digits(unsigned(entry.long_line), 3)) +
                              " |";
            for (unsigned b = segment * blocks_each; b < (segment + 1) * blocks_each; ++b)
                for (unsigned i = 0; i < array_inputs; ++i)
                    if (data_.input_lines[std::size_t(b) * array_inputs + i] == int(entry.number) && input(b, i) >= 0)
                        row += " " + block_name(b) + "-" + digits(i, 2);
            for (const auto& drive : data_.long_line_list)
                if (drive.segment == segment && drive.line == entry.number)
                    row += " Long " + digits(drive.number, 3);
            line(row);
        }
        line(dash);
    }

    void long_lines()
    {
        title("Segment Interconnect Lines");
        line();
        line("  +- Line No.");
        line("  |          Signal    Driven by     Heard by Lines of Segments");
        line("--|--|-----------------------------|---------------------------------------");
        for (const auto& entry : data_.long_line_list) {
            std::string row = "Lg" + digits(entry.number, 3) + "|" + right(signal(entry.signal).name, 15) + "  " +
                              "Seg " + std::to_string(entry.segment) + " Ln " + digits(entry.line, 3) + " |";
            for (unsigned segment = 0; segment < data_.lines.size(); ++segment)
                for (const auto& heard : data_.lines[segment])
                    if (heard.long_line == int(entry.number))
                        row += " " + std::to_string(segment) + "-" + digits(heard.number, 3);
            line(row);
        }
        line(dash);
    }
};
}  // namespace

std::string render_mach5_place_report(const Mach5ReportData& data)
{
    return PlaceReport(data).text();
}
}  // namespace machxl
