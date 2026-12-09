#include "fitter_mach5_report.hpp"
#include <algorithm>
#include <functional>

namespace machxl {
namespace {
using Kind                      = Mach5ReportSignal::Kind;
constexpr unsigned cells        = Mach5DeviceLayout::cells_per_block;
constexpr unsigned blocks_each  = Mach5DeviceLayout::blocks_per_segment;
constexpr unsigned array_inputs = Mach5DeviceLayout::inputs_per_block;

const char* key = R"(Timing Analysis KEY:
One unit of delay time is equivalent to one level of the interconnect
     between a source and the logic array of the block that reads it:
     1 for a macrocell or an I/O pin of the block itself,
     2 through a block-interconnect line of the segment,
     3 through a segment-interconnect line.
..   Delay ( in this column ) not applicable to the indicated signal.
TSU, Set-Up Time,
     represents the number of levels between
     an input pin and a register setup before clock.
     TSU is reported on the register.
TCO, Clocked Output-to-Pin Time ( 0 for a register on a pin ),
     represents the number of levels between
     a clocked register and an output pin.
     TCO is reported on the register.
TPD, Propagation Delay Time ( calculated only for combinatorial eqns.),
     represents the number of levels between
     an input pin and an output pin.
     TPD is reported on the output pin.
TCR, Clocked Output-to-Register Time,
     represents the number of levels between
     a clocked register and the register it drives ( before clock ).
     TCR is reported on the driving register.
)";

std::string right(const std::string& text, std::size_t width)
{
    return text.size() >= width ? text : std::string(width - text.size(), ' ') + text;
}
std::string block_name(unsigned block)
{
    return std::to_string(block / blocks_each) + char('A' + block % blocks_each);
}

// The least and the greatest number of levels of the paths of one kind.
struct Range
{
    int least = -1, greatest = -1;
    void add(int low, int high)
    {
        least    = least < 0 ? low : std::min(least, low);
        greatest = std::max(greatest, high);
    }
    void add(const Range& before, int levels)
    {
        if (before.least >= 0)
            add(before.least + levels, before.greatest + levels);
    }
};

class Timing
{
   public:
    explicit Timing(const Mach5ReportData& data) : data_(data), readers_(data.signals.size())
    {
        for (std::size_t n = 0; n < data_.signals.size(); ++n)
            if (logic(int(n)))
                for (const int read : data_.signals[n].data_reads)
                    readers_[std::size_t(read)].push_back(int(n));
    }

    std::string text()
    {
        const auto title = "Design Name = " + data_.name;
        std::string out  = "\n" + std::string(title.size() + 4, '*') + "\n* " + title + " *\n" +
                          std::string(title.size() + 4, '*') +
                          "\n\n\n*******************\n* TIMING ANALYSIS *\n*******************\n\n" + key;
        out += "\n                  LOGIC\nSIGNAL NAME       BLOCK  #levels";
        bool any = false;
        for (std::size_t n = 0; n < data_.signals.size(); ++n)
            for (unsigned b = 0; b < data_.layout->blocks(); ++b)
                if (const auto levels = mach5_route_levels(data_, int(n), b)) {
                    out += "\n" + right(data_.signals[n].name, 16) + right(block_name(b), 7) +
                           right(std::to_string(levels), 9);
                    any = true;
                }
        if (!any)
            out += "\n*** NO ROUTES ****";
        out += "\n";
        // The paths of a signal: to it from the input pins, and from it to
        // the registers and to the output pins.
        std::vector<Range> from_pins(data_.signals.size()), to_registers(from_pins), to_pins(from_pins);
        walk(from_pins, [&](int n, Range& range, const std::function<Range(int)>& of) {
            if (logic(n))
                for (const int read : signal(n).data_reads)
                    if (const int levels = this->levels(read, n)) {
                        if (signal(read).kind == Kind::Input)
                            range.add(levels, levels);
                        else if (signal(read).kind == Kind::Combinatorial)
                            range.add(of(read), levels);
                    }
        });
        walk(to_registers, [&](int n, Range& range, const std::function<Range(int)>& of) {
            for (const int reader : readers_[std::size_t(n)])
                if (const int levels = this->levels(n, reader)) {
                    if (signal(reader).kind == Kind::Combinatorial)
                        range.add(of(reader), levels);
                    else
                        range.add(levels, levels);
                }
        });
        walk(to_pins, [&](int n, Range& range, const std::function<Range(int)>& of) {
            for (const int reader : readers_[std::size_t(n)])
                if (const int levels = this->levels(n, reader)) {
                    if (signal(reader).kind != Kind::Combinatorial)
                        continue;
                    if (signal(reader).pin)
                        range.add(levels, levels);
                    range.add(of(reader), levels);
                }
        });
        if (recursive_) {
            out += "\nDesign contains recursive combinatorial paths of indeterminate timing.\n\n";
            return out;
        }
        out +=
            "\n                    TSU       TCO       TPD       TCR\n"
            "                  #levels   #levels   #levels   #levels\n"
            "SIGNAL NAME       min  max  min  max  min  max  min  max";
        struct Row
        {
            int signal = 0, greatest = 0;
            Range delays[4];
        };
        std::vector<Row> rows;
        for (std::size_t n = 0; n < data_.signals.size(); ++n) {
            if (!logic(int(n)))
                continue;
            Row row;
            row.signal = int(n);
            if (signal(int(n)).kind == Kind::Combinatorial) {
                if (signal(int(n)).pin)
                    row.delays[2] = from_pins[n];
            } else {
                row.delays[0] = from_pins[n];
                row.delays[1] = to_pins[n];
                if (signal(int(n)).pin)
                    row.delays[1].add(0, 0);
                row.delays[3] = to_registers[n];
            }
            row.greatest = -1;
            for (const auto& range : row.delays)
                row.greatest = std::max(row.greatest, range.greatest);
            if (row.greatest >= 0)
                rows.push_back(row);
        }
        std::stable_sort(rows.begin(), rows.end(), [](const Row& a, const Row& b) { return a.greatest > b.greatest; });
        const auto value = [](int levels) { return right(levels < 0 ? ".." : std::to_string(levels), 4) + " "; };
        for (const auto& row : rows) {
            std::string line = right(signal(row.signal).name, 16);
            for (const auto& range : row.delays)
                line += value(range.least) + value(range.greatest);
            while (line.back() == ' ')
                line.pop_back();
            out += "\n" + line;
        }
        if (rows.empty())
            out += "\n*** NO DELAYS ****";
        out += "\n";
        return out;
    }

   private:
    const Mach5ReportData& data_;
    std::vector<std::vector<int>> readers_;  // the signals whose sum or XOR term reads a signal
    bool recursive_ = false;

    const Mach5ReportSignal& signal(int number) const { return data_.signals[std::size_t(number)]; }
    bool logic(int number) const { return signal(number).kind != Kind::Input && signal(number).cell >= 0; }
    // The levels from a signal to the logic of a reader.
    int levels(int source, int reader) const
    {
        return int(mach5_route_levels(data_, source, unsigned(signal(reader).cell) / cells));
    }
    // Fills `ranges` signal by signal: `step` gives the range of a signal
    // from the ranges of its neighbours, which it asks for through `of`.
    // A signal that depends on itself has no range.
    using Step = std::function<void(int, Range&, const std::function<Range(int)>&)>;
    void walk(std::vector<Range>& ranges, const Step& step)
    {
        std::vector<char> state(ranges.size(), 0);  // 1 in work, 2 done
        std::function<Range(int)> of = [&](int n) {
            auto& mine = state[std::size_t(n)];
            if (mine == 1)
                recursive_ = true;
            if (mine)
                return ranges[std::size_t(n)];
            mine = 1;
            Range range;
            step(n, range, of);
            ranges[std::size_t(n)] = range;
            mine                   = 2;
            return range;
        };
        for (std::size_t n = 0; n < ranges.size(); ++n)
            of(int(n));
    }
};
}  // namespace

unsigned mach5_route_levels(const Mach5ReportData& data, int signal, unsigned block)
{
    for (unsigned i = 0; i < array_inputs; ++i) {
        const auto at = std::size_t(block) * array_inputs + i;
        if (data.array_inputs[at] != signal)
            continue;
        if (data.input_lines[at] < 0)
            return 1;
        for (const auto& line : data.lines[block / blocks_each])
            if (int(line.number) == data.input_lines[at])
                return line.source >= 0 ? 2 : 3;
        return 2;
    }
    return 0;
}

std::string render_mach5_timing_report(const Mach5ReportData& data)
{
    return Timing(data).text();
}
}  // namespace machxl
