#include "lc4k_design.hpp"
#include "logic.hpp"
#include "pla_input.hpp"
#include "pla_text.hpp"
#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <set>
#include <sstream>

namespace machxl {
namespace lc4k {
namespace {
std::string upper(std::string text)
{
    for (auto& c : text)
        c = char(std::toupper(static_cast<unsigned char>(c)));
    return text;
}

std::string trimmed(const std::string& text)
{
    const auto first = text.find_first_not_of(" \t\r\n");
    if (first == std::string::npos)
        return {};
    return text.substr(first, text.find_last_not_of(" \t\r\n") - first + 1);
}

// The product of a PLA row: nullopt when it reads a net in both polarities.
std::optional<Product> row_product(const std::vector<int>& nets, const std::string& pattern)
{
    Product product;
    for (std::size_t i = 0; i < pattern.size() && i < nets.size(); ++i) {
        if (pattern[i] != '0' && pattern[i] != '1')
            continue;
        product.push_back({nets[i], pattern[i] == '0'});
    }
    std::sort(product.begin(), product.end());
    product.erase(std::unique(product.begin(), product.end()), product.end());
    for (std::size_t i = 1; i < product.size(); ++i)
        if (product[i].net == product[i - 1].net)
            return std::nullopt;
    return product;
}

Cover make_cover(const std::vector<int>& nets, const std::vector<std::string>& rows, bool inverted,
                 const std::string& label)
{
    Cover cover;
    cover.present  = true;
    cover.inverted = inverted;
    cover.label    = label;
    std::set<Product> seen;
    for (const auto& row : rows)
        if (auto product = row_product(nets, row); product && seen.insert(*product).second)
            cover.products.push_back(std::move(*product));
    return cover;
}

void assign(Cover& slot, Cover cover, const std::string& signal)
{
    if (slot.present)
        throw LogicError("output written twice: " + cover.label + " (" + signal + ")");
    slot = std::move(cover);
}

void set_storage(Signal& signal, Storage storage, const std::string& label)
{
    if (signal.storage != Storage::Input && signal.storage != storage)
        throw LogicError(label + ": " + signal.name + " has two kinds of storage");
    signal.storage = storage;
}

// The checks every reader shares.
void check(Design& design)
{
    for (auto& signal : design.signals) {
        if (!signal.has_logic()) {
            if (signal.clock.present || signal.enable.present || signal.reset.present || signal.preset.present ||
                signal.output_enable.present)
                throw LogicError(signal.name + ": a control function without logic");
            continue;
        }
        if (signal.storage == Storage::Combinatorial &&
            (signal.clock.present || signal.enable.present || signal.reset.present || signal.preset.present))
            throw LogicError(signal.name + ": a clock, clock enable, reset or preset without a register");
        if ((signal.registered() || signal.storage == Storage::Latch) && !signal.clock.present)
            throw LogicError(signal.name + (signal.storage == Storage::Latch ? ": the latch has no enable"
                                                                             : ": the register has no clock"));
        if (signal.storage == Storage::Latch && signal.enable.present)
            throw LogicError(signal.name + ": a latch has no clock enable");
        if (signal.exclusive.present && !signal.data.present)
            throw LogicError(signal.name + ": one half of an XOR");
        if (signal.output_enable.present && !signal.pin)
            throw LogicError(signal.name + ": an output enable of a node");
    }
}
}  // namespace

std::string Part::part_name() const
{
    char text[64];
    lc4k_part_name(device, package, text, sizeof text);
    return text;
}

std::string Part::short_name() const
{
    char text[64];
    lc4k_short_name(device, package, text, sizeof text);
    return text;
}

std::optional<Part> select_part(const std::string& name)
{
    const auto text = trimmed(name);
    if (text.empty() || text.size() > 60)
        return std::nullopt;
    const Lc4kPackage* package = nullptr;
    const auto* device         = lc4k_device_by_name(text.c_str(), 0, &package);
    if (!device) {
        // An LC4000 device with an unknown package is an error, not another
        // family's part.
        for (int i = 0; i < lc4k_n_devices; ++i) {
            const std::string known = lc4k_devices[i].name;
            if (upper(text).compare(0, known.size(), known) == 0 &&
                (text.size() == known.size() || !std::isalnum(static_cast<unsigned char>(text[known.size()])) ||
                 std::isalpha(static_cast<unsigned char>(text[known.size()]))))
                throw LogicError("unknown package of " + known + ": " + text);
        }
        return std::nullopt;
    }
    if (!package)
        throw LogicError(text + " names no package");
    Part part;
    part.device  = device;
    part.package = package;
    part.label   = text;
    return part;
}

int find_pin(const Part& part, const std::string& name)
{
    const auto& package = *part.package;
    for (int i = 0; i < package.n_pins; ++i)
        if (upper(package.pins[i].name) == upper(name))
            return i;
    if (!name.empty() && name.find_first_not_of("0123456789") == std::string::npos && name.size() < 6) {
        const int number = std::stoi(name);
        if (number >= 1 && number <= package.n_pins)
            return number - 1;
    }
    return -1;
}

int Design::find(const std::string& name) const
{
    const auto found = index.find(name);
    return found == index.end() ? -1 : found->second;
}

int Design::add(const std::string& name, bool pin)
{
    if (find(name) >= 0)
        throw LogicError("signal declared twice: " + name);
    Signal signal;
    signal.name = name;
    signal.pin  = pin;
    index.emplace(name, int(signals.size()));
    signals.push_back(std::move(signal));
    return int(signals.size()) - 1;
}

int Design::net(int signal, NetKind kind)
{
    for (std::size_t i = 0; i < nets.size(); ++i)
        if (nets[i].signal == signal && nets[i].kind == kind)
            return int(i);
    nets.push_back({signal, kind});
    return int(nets.size()) - 1;
}

Design read_tt4(const std::string& text, const std::string& name)
{
    Design design;
    design.name = name;
    std::istringstream in(text);
    std::string body, header, list;
    std::vector<std::pair<std::string, std::string>> records;
    for (std::string line; std::getline(in, line);) {
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        if (line.compare(0, 2, "#$") == 0) {
            if (!header.empty())
                records.emplace_back(header, list);
            std::istringstream words(line.substr(2));
            header.clear();
            words >> header;
            std::getline(words, list);
            continue;
        }
        if (!header.empty() && !line.empty() && (line[0] == ' ' || line[0] == '\t')) {
            list += ' ' + line;
            continue;
        }
        if (!header.empty()) {
            records.emplace_back(header, list);
            header.clear();
        }
        body += line + '\n';
    }
    if (!header.empty())
        records.emplace_back(header, list);
    for (const auto& [key, value] : records) {
        if (key != "PINS" && key != "NODES")
            continue;
        std::istringstream words(value);
        std::size_t count = 0;
        if (!(words >> count))
            throw LogicError("invalid #$ " + key + " record");
        std::vector<std::string> names;
        for (std::string word; words >> word;)
            names.push_back(word);
        if (names.size() != count)
            throw LogicError("#$ " + key + " record count does not match its entries");
        for (const auto& signal : names)
            design.add(signal, key == "PINS");
    }
    std::istringstream directives(body);
    std::vector<std::string> tokens;
    for (std::string token; directives >> token;)
        tokens.push_back(std::move(token));
    for (std::size_t i = 0; i + 1 < tokens.size(); ++i) {
        if (tokens[i] == ".type" && tokens[i + 1] != "f")
            throw LogicError("only .type f PLAs are supported");
        if (tokens[i] == ".phase" && tokens[i + 1].find_first_not_of('1') != std::string::npos)
            throw LogicError("complemented .phase outputs are not supported");
    }
    const auto pla = parse_pla_text(body);
    if (pla.malformed)
        throw LogicError("malformed PLA rows or labels");
    if (pla.outputs.empty())
        throw LogicError("PLA has no outputs");
    // The outputs first: they tell which signals have logic.
    struct Output
    {
        int signal;
        std::string function;
        bool inverted;
        std::string label;
    };
    std::vector<Output> outputs;
    for (const auto& label : pla.outputs) {
        auto rest     = label;
        bool inverted = false;
        while (!rest.empty() && rest.back() == '-') {
            inverted = !inverted;
            rest.pop_back();
        }
        std::string function;
        static const std::set<std::string> functions{"D", "T", "C", "CE", "AR", "AP", "OE", "LH", "X1", "X2"};
        auto dot = rest.rfind('.');
        if (dot != std::string::npos && functions.count(upper(rest.substr(dot + 1)))) {
            function = upper(rest.substr(dot + 1));
            rest     = rest.substr(0, dot);
            dot      = rest.rfind('.');
            if ((function == "X1" || function == "X2") && dot != std::string::npos &&
                (upper(rest.substr(dot + 1)) == "D" || upper(rest.substr(dot + 1)) == "T")) {
                function = upper(rest.substr(dot + 1)) + "." + function;
                rest     = rest.substr(0, dot);
            }
        } else if (dot != std::string::npos && design.find(rest) < 0) {
            throw LogicError("Extension ." + rest.substr(dot + 1) + " is not supported for '.ob'");
        }
        int signal = design.find(rest);
        if (signal < 0)
            signal = design.add(rest, false);
        outputs.push_back({signal, std::move(function), inverted, label});
    }
    std::vector<bool> has_logic(design.signals.size()), has_enable(design.signals.size()), latch(design.signals.size());
    for (const auto& output : outputs) {
        const auto& f = output.function;
        if (f.empty() || f == "D" || f == "T" || f == "X1" || f == "X2" || f[1] == '.')
            has_logic[std::size_t(output.signal)] = true;
        if (f == "OE")
            has_enable[std::size_t(output.signal)] = true;
        if (f == "LH")
            latch[std::size_t(output.signal)] = true;
    }
    std::vector<int> nets;
    for (const auto& input : pla.inputs) {
        auto signal_name = input;
        std::string kind;
        if (const auto dot = input.rfind('.'); dot != std::string::npos && design.find(input) < 0) {
            signal_name = input.substr(0, dot);
            kind        = upper(input.substr(dot + 1));
        }
        const int signal = design.find(signal_name);
        if (signal < 0)
            throw LogicError("input " + input + " is not a declared pin or node");
        NetKind net_kind;
        if (kind == "PIN")
            net_kind = NetKind::Pad;
        else if (kind == "Q" || kind == "D")
            net_kind = NetKind::Feedback;
        else if (kind.empty())
            net_kind = (has_logic[std::size_t(signal)] && !has_enable[std::size_t(signal)]) ||
                               !design.signals[std::size_t(signal)].pin
                           ? NetKind::Feedback
                           : NetKind::Pad;
        else
            throw LogicError("input " + input + ": unknown function ." + kind);
        // A node without logic may be an output of the oscillator
        // (check_sources).
        if (net_kind == NetKind::Feedback && !has_logic[std::size_t(signal)] && design.signals[std::size_t(signal)].pin)
            throw LogicError("input " + input + " reads a signal without logic");
        if (net_kind == NetKind::Pad && !design.signals[std::size_t(signal)].pin)
            throw LogicError("input " + input + " reads the pin of a node");
        nets.push_back(design.net(signal, net_kind));
    }
    for (std::size_t column = 0; column < outputs.size(); ++column) {
        const auto& output = outputs[column];
        auto& signal       = design.signals[std::size_t(output.signal)];
        auto cover         = make_cover(nets, pla.terms[column], output.inverted, output.label);
        const auto& f      = output.function;
        const std::string base = f.size() > 2 && f[1] == '.' ? f.substr(0, 1) : f.empty() || f[0] == 'X' ? "" : f;
        const std::string half = f.size() >= 2 && f[f.size() - 2] == 'X' ? f.substr(f.size() - 2) : "";
        if (f == "C" || f == "LH")
            assign(signal.clock, std::move(cover), signal.name);
        else if (f == "CE")
            assign(signal.enable, std::move(cover), signal.name);
        else if (f == "AR")
            assign(signal.reset, std::move(cover), signal.name);
        else if (f == "AP")
            assign(signal.preset, std::move(cover), signal.name);
        else if (f == "OE")
            assign(signal.output_enable, std::move(cover), signal.name);
        else {
            const auto storage = base == "D" ? (latch[std::size_t(output.signal)] ? Storage::Latch : Storage::DRegister)
                                 : base == "T" ? Storage::TRegister
                                               : Storage::Combinatorial;
            set_storage(signal, storage, output.label);
            assign(half == "X2" ? signal.exclusive : signal.data, std::move(cover), signal.name);
        }
    }
    for (std::size_t s = 0; s < design.signals.size(); ++s)
        if (latch[s] && design.signals[s].storage != Storage::Latch)
            throw LogicError(design.signals[s].name + ": a latch enable without a D function");
    check(design);
    name_oscillator(design);
    for (const auto& [key, value] : records)
        if (key == "PROPERTY")
            apply_property(design, value);
    return design;
}

Design design_from_pla(const MachfitrPla& input, const Part& part)
{
    Design design;
    design.name = input.design.chip.empty() ? "design" : input.design.chip;
    design.part = input.device_label;
    const int cells = part.die().n_glbs * 16;
    std::vector<int> active_low;  // signals of pins declared active low
    for (const auto& pin : input.design.pins) {
        if (!pin.pair.empty())
            throw LogicError(pin.name + ": LC4000 designs declare no input pairing");
        if (pin.inverted && pin.node)
            throw LogicError(pin.name + ": a node has no polarity");
        const int signal = design.add(pin.name, !pin.node);
        if (pin.inverted)
            active_low.push_back(signal);
        if (pin.number == 0)
            continue;
        if (pin.node) {
            // Node numbers count from 2, one per macrocell (the package
            // pins come before them). They are checked; the fitter places
            // the nodes, which an -lci Node constraint can fix.
            if (pin.number < 2 || int(pin.number) > cells + 1)
                throw LogicError(pin.name + ": " + part.part_name() + " has no node " + std::to_string(pin.number));
            continue;
        }
        const auto location = std::to_string(pin.number);
        if (find_pin(part, location) < 0)
            throw LogicError(pin.name + ": the package has no pin " + location);
        design.signals[std::size_t(signal)].location = location;
    }
    const auto& pla = input.pla;
    std::vector<bool> has_logic(design.signals.size()), has_enable(design.signals.size());
    struct Output
    {
        int signal;
        std::string function;
        bool inverted;
    };
    std::vector<Output> outputs;
    for (const auto& label : pla.outputs) {
        auto rest     = label;
        bool inverted = false;
        while (!rest.empty() && (rest.back() == '-' || rest.back() == '%')) {
            if (rest.back() == '-')
                inverted = !inverted;
            rest.pop_back();
        }
        const auto dot   = rest.rfind('.');
        const auto name  = rest.substr(0, dot);
        std::string function = dot == std::string::npos ? std::string{} : rest.substr(dot + 1);
        const int signal = design.find(name);
        if (signal < 0)
            throw LogicError("output " + name + " is not a declared pin or node");
        outputs.push_back({signal, function, inverted});
        if (function.empty() || function == "REG" || function == "T" || function == "G" ||
            function.compare(0, 3, "XOR") == 0)
            has_logic[std::size_t(signal)] = true;
        if (function == "OE")
            has_enable[std::size_t(signal)] = true;
    }
    // The bare name of an output with an output enable reads its pin, of
    // another signal with logic its macrocell; x.io reads the pin, x.reg
    // the macrocell.
    std::vector<int> nets;
    for (std::size_t i = 0; i < pla.inputs.size(); ++i) {
        const auto& name = pla.inputs[i];
        const int signal = design.find(name);
        if (signal < 0)
            throw LogicError("input " + name + " is not a declared pin or node");
        const auto s    = std::size_t(signal);
        const auto read = i < input.input_reads.size() ? input.input_reads[i] : InputRead::Signal;
        // A node without logic may be an output of the oscillator
        // (check_sources).
        auto kind = (has_logic[s] && !has_enable[s]) || !design.signals[s].pin ? NetKind::Feedback : NetKind::Pad;
        if (read != InputRead::Signal)
            kind = read == InputRead::Pin ? NetKind::Pad : NetKind::Feedback;
        if (kind == NetKind::Pad && !design.signals[s].pin)
            throw LogicError("input " + name + " reads a node without logic");
        if (kind == NetKind::Feedback && !has_logic[s] && design.signals[s].pin)
            throw LogicError("input " + name + " reads the macrocell of a signal without logic");
        nets.push_back(design.net(signal, kind));
    }
    for (std::size_t column = 0; column < outputs.size(); ++column) {
        const auto& output = outputs[column];
        auto& signal       = design.signals[std::size_t(output.signal)];
        auto cover         = make_cover(nets, pla.terms[column], output.inverted, pla.outputs[column]);
        auto f             = output.function;
        bool right         = false;
        if (f.compare(0, 3, "XOR") == 0) {
            right = f.compare(0, 4, "XORR") == 0;
            f     = f.size() > 5 ? f.substr(5) : std::string{};
        }
        if (f.empty() || f == "COM" || f == "REG" || f == "T" || f == "G") {
            const auto storage = f == "REG" ? Storage::DRegister
                                 : f == "T" ? Storage::TRegister
                                 : f == "G" ? Storage::Latch
                                            : Storage::Combinatorial;
            set_storage(signal, storage, pla.outputs[column]);
            assign(right ? signal.exclusive : signal.data, std::move(cover), signal.name);
        } else if (f == "C")
            assign(signal.clock, std::move(cover), signal.name);
        else if (f == "CE")
            assign(signal.enable, std::move(cover), signal.name);
        else if (f == "RE")
            assign(signal.reset, std::move(cover), signal.name);
        else if (f == "PR")
            assign(signal.preset, std::move(cover), signal.name);
        else if (f == "OE")
            assign(signal.output_enable, std::move(cover), signal.name);
        else
            throw LogicError("Extension ." + f + " is not supported for '.ob'");
    }
    // An XORL half alone is the function.
    for (auto& signal : design.signals)
        if (signal.exclusive.present && !signal.data.present)
            std::swap(signal.data, signal.exclusive);
    // Registers and latches power up low. An active-low pin shows the
    // complement of its register, which the macrocell has no inverter
    // for behind the register: the macrocell holds the complement, with
    // its data inverted (a toggle stays), reset and preset exchanged and
    // power-up high, and the logic that reads it (from the macrocell or,
    // as the pin's input, from the pad) reads its complement.
    for (auto& signal : design.signals)
        if (signal.registered() || signal.storage == Storage::Latch)
            signal.power_up = 0;
    std::set<int> complemented;
    for (int s : active_low) {
        auto& signal = design.signals[std::size_t(s)];
        if (!signal.registered() && signal.storage != Storage::Latch)
            throw LogicError(signal.name + ": an active-low pin needs a register or latch, or the complement "
                                           "in its function");
        if (signal.storage != Storage::TRegister)
            signal.data.inverted = !signal.data.inverted;
        std::swap(signal.reset, signal.preset);
        signal.power_up = 1;
        for (std::size_t n = 0; n < design.nets.size(); ++n)
            if (design.nets[n].signal == s)
                complemented.insert(int(n));
    }
    if (!complemented.empty())
        for (auto& signal : design.signals)
            for (auto* cover : {&signal.data, &signal.exclusive, &signal.clock, &signal.enable, &signal.reset,
                                &signal.preset, &signal.output_enable})
                for (auto& product : cover->products) {
                    for (auto& literal : product)
                        if (complemented.count(literal.net))
                            literal.negated = !literal.negated;
                    std::sort(product.begin(), product.end());
                }
    check(design);
    name_oscillator(design);
    for (const auto& property : input.properties)
        apply_property(design, property);
    return design;
}

// PROPERTY LATTICE { TIMER_DIV = 1024 }; as the PLA has it: "LATTICE
// TIMER_DIV = 1024".
void apply_property(Design& design, const std::string& property)
{
    std::istringstream words(property);
    std::string vendor, key, equal, value;
    words >> vendor >> key >> equal >> value;
    if (upper(std::move(vendor)) == "LATTICE" && upper(std::move(key)) == "TIMER_DIV" && equal == "=")
        design.oscillator.divider = std::atol(value.c_str());
}

void name_oscillator(Design& design)
{
    for (std::size_t s = 0; s < design.signals.size(); ++s) {
        const auto& signal = design.signals[s];
        if (signal.pin)
            continue;
        const auto name = upper(signal.name);
        auto& o         = design.oscillator;
        int* field      = name == "OSCOUT"      ? &o.oscout
                          : name == "TIMEROUT"  ? &o.timerout
                          : name == "DYNOSCDIS" ? &o.disable
                          : name == "TIMERRES"  ? &o.reset
                                                : nullptr;
        if (field)
            *field = int(s);
    }
}

void check_sources(const Design& design)
{
    const auto& o = design.oscillator;
    for (const auto& net : design.nets) {
        const auto& signal = design.signals[std::size_t(net.signal)];
        if (net.kind == NetKind::Feedback && !signal.has_logic() && net.signal != o.oscout && net.signal != o.timerout)
            throw LogicError("input " + signal.name + " reads a node without logic");
    }
    for (int s : {o.oscout, o.timerout})
        if (s >= 0 && (design.signals[std::size_t(s)].pin || design.signals[std::size_t(s)].has_logic()))
            throw LogicError(design.signals[std::size_t(s)].name +
                             ": an output of the oscillator is a node without logic");
    for (int s : {o.disable, o.reset})
        if (s >= 0 && !design.signals[std::size_t(s)].has_logic())
            throw LogicError(design.signals[std::size_t(s)].name + ": an input of the oscillator needs logic");
    if (o.divider != 128 && o.divider != 1024 && o.divider != 1048576)
        throw LogicError("TIMER_DIV " + std::to_string(o.divider) + ": the timer divides by 128, 1024 or 1048576");
}

TimingTarget timing_target(const std::string& kind, const std::string& value, const std::string& name)
{
    TimingTarget target;
    target.name     = name;
    const auto type = upper(kind);
    if (type == "TPD")
        target.kind = TimingTarget::PD;
    else if (type == "TCO")
        target.kind = TimingTarget::CO;
    else if (type == "TSU")
        target.kind = TimingTarget::SU;
    else if (type == "FMAX")
        target.kind = TimingTarget::FMAX;
    else
        throw LogicError(name + ": unknown timing target " + kind);
    // A number, then perhaps its unit: "7.5", "7.5 ns", "100MHz".
    const auto text  = trimmed(value);
    std::size_t used = 0;
    double number    = 0;
    try {
        number = std::stod(text, &used);
    } catch (const std::exception&) {
        used = 0;
    }
    const auto unit = upper(trimmed(text.substr(used)));
    const bool mhz  = target.kind == TimingTarget::FMAX;
    if (!used || !(number > 0) || number > 1e6 || !(unit.empty() || unit == (mhz ? "MHZ" : "NS")))
        throw LogicError(name + ": " + value + " is no " + (mhz ? "frequency in MHz" : "time in ns"));
    // In units of 10 ps; of fMAX the period.
    target.limit = int((mhz ? 1e5 / number : number * 100) + 0.5);
    return target;
}

void apply_lci(Design& design, const std::string& text)
{
    std::istringstream in(text);
    std::string section;
    unsigned number = 0;
    // Constraints of signals the design does not have (left over from an
    // earlier version of it) are ignored.
    Signal ignored;
    auto signal_of = [&](const std::string& name) -> Signal& {
        const int s = design.find(name);
        if (s < 0) {
            ignored = Signal{};
            return ignored;
        }
        return design.signals[std::size_t(s)];
    };
    std::vector<std::string> lines;
    for (std::string line; std::getline(in, line);)
        lines.push_back(trimmed(line.substr(0, line.find("//"))));
    for (std::size_t at = 0; at < lines.size(); ++at) {
        number    = unsigned(at + 1);
        auto line = lines[at];
        if (line.empty() || line[0] == ';' || line[0] == '#')
            continue;
        if (line[0] == '[') {
            section = upper(trimmed(line.substr(1, line.find(']') - 1)));
            continue;
        }
        const auto equal = line.find('=');
        if (equal == std::string::npos)
            continue;
        // A list may go on over the following lines up to its ';'.
        while (line.back() != ';' && at + 1 < lines.size() && !lines[at + 1].empty() && lines[at + 1][0] != '[' &&
               lines[at + 1].find('=') == std::string::npos)
            line += " " + lines[++at];
        const auto key = trimmed(line.substr(0, equal));
        auto value     = trimmed(line.substr(equal + 1));
        if (!value.empty() && value.back() == ';')
            value.pop_back();
        std::vector<std::string> fields;
        std::istringstream parts(value);
        for (std::string field; std::getline(parts, field, ',');)
            fields.push_back(trimmed(field));
        const auto ukey = upper(key);
        if (section == "DEVICE") {
            if (ukey == "PARTNUMBER")
                design.part = trimmed(value);
            else if (ukey == "SPEED")
                design.speed = trimmed(value);
            else if (ukey == "DEFAULT_DEVICE_IO_TYPES" && !fields.empty())
                design.default_io_type = upper(fields[0]);
        } else if (section == "LOCATION ASSIGNMENTS") {
            if (ukey == "LAYER")
                continue;
            if (fields.size() < 2)
                throw LogicError("constraint line " + std::to_string(number) + ": malformed location");
            auto& signal     = signal_of(key);
            const auto kind  = upper(fields[0]);
            const auto field = [&](std::size_t i) -> std::string {
                return i < fields.size() && fields[i] != "-" ? fields[i] : "";
            };
            if (kind == "PIN")
                signal.location = field(1);
            else if (kind != "NODE")
                throw LogicError("constraint line " + std::to_string(number) + ": unknown location " + fields[0]);
            const auto glb = upper(field(3));
            int block      = -1;
            if (!glb.empty()) {
                if (glb.size() == 1 && glb[0] >= 'A' && glb[0] <= 'P')
                    block = glb[0] - 'A';
                else if (glb.size() == 2 && glb[1] == 'X' && glb[0] >= 'A' && glb[0] <= 'P')
                    block = 16 + glb[0] - 'A';
                else
                    throw LogicError("constraint line " + std::to_string(number) + ": unknown GLB " + glb);
                signal.glb = block;
            }
            const auto mc = field(4);
            if (!mc.empty()) {
                if (block < 0 || mc.find_first_not_of("0123456789") != std::string::npos || mc.size() > 2 ||
                    std::stoi(mc) > 15)
                    throw LogicError("constraint line " + std::to_string(number) + ": unknown macrocell " + mc);
                // The macrocell of a pin is its I/O cell; that of a node
                // holds its logic.
                if (kind == "NODE")
                    signal.cell = 16 * block + std::stoi(mc);
            }
        } else if (section == "OSCTIMER ASSIGNMENTS") {
            if (ukey != "OSCTIMER")
                continue;
            // OSCTIMER = DYNOSCDIS, TIMERRES, OSCOUT, TIMEROUT, TIMER_DIV
            if (fields.size() != 5)
                throw LogicError("constraint line " + std::to_string(number) + ": malformed OSCTIMER");
            auto& o         = design.oscillator;
            int* signals[4] = {&o.disable, &o.reset, &o.oscout, &o.timerout};
            for (std::size_t i = 0; i < 4; ++i)
                *signals[i] = fields[i] == "-" ? -1 : design.find(fields[i]);
            o.divider = std::atol(fields[4].c_str());
        } else if (section == "IO TYPES") {
            if (ukey == "LAYER" || fields.empty())
                continue;
            auto& signal    = signal_of(key);
            const auto type = upper(fields[0]);
            signal.io_type  = type;
            if (type.find("_OD") != std::string::npos)
                signal.open_drain = 1;
            if (type.find("33") != std::string::npos || type.find("25") != std::string::npos ||
                type.find("LVTTL") != std::string::npos || type.find("PCI") != std::string::npos)
                signal.threshold = 0;
            else if (type.find("18") != std::string::npos || type.find("15") != std::string::npos)
                signal.threshold = 1;
        } else if (section == "SLEWRATE") {
            if (ukey == "LAYER")
                continue;
            // "signal = SLOW", "Default = SLOW" or "SLOW = signal, signal, ...".
            const auto v = upper(std::move(value));
            if (ukey == "SLOW" || ukey == "FAST") {
                for (const auto& name : fields)
                    if (!name.empty())
                        signal_of(name).slew = ukey == "SLOW";
            } else if (v == "SLOW" || v == "FAST")
                (ukey == "DEFAULT" ? design.default_slew : signal_of(key).slew) = v == "SLOW";
        } else if (section == "FAST BYPASS") {
            // "FORCED = signal, ...;" and "NONE = signal, ...;"
            if (ukey == "FORCED" || ukey == "NONE")
                for (const auto& name : fields)
                    if (!name.empty())
                        signal_of(name).fast_path = ukey == "FORCED";
        } else if (section == "TIMING CONSTRAINTS") {
            // "tPD_0 = 7.5, a, y;": a target, then the signals of its
            // paths, from and to; none or "*" for any. "fMAX_1 = 100, clk;"
            const auto kind = upper(key.substr(0, key.find('_')));
            if (kind != "TPD" && kind != "TCO" && kind != "TSU" && kind != "FMAX")
                continue;
            if (fields.empty() || fields.size() > 3)
                throw LogicError("constraint line " + std::to_string(number) + ": malformed timing target");
            auto target = timing_target(kind, fields[0], "constraint line " + std::to_string(number));
            target.name = key;
            auto name   = [&](std::size_t i) -> std::string {
                return i < fields.size() && fields[i] != "*" ? fields[i] : "";
            };
            target.from = name(1);
            target.to   = name(2);
            design.targets.push_back(std::move(target));
        } else if (section == "PULLUP") {
            if (ukey == "LAYER")
                continue;
            const auto v = upper(std::move(value));
            int pull     = -1;
            if (v.find("DOWN") != std::string::npos)
                pull = LC4K_PULL_PULLDOWN;
            else if (v.find("UP") != std::string::npos)
                pull = LC4K_PULL_PULLUP;
            else if (v.find("HOLD") != std::string::npos || v.find("KEEP") != std::string::npos)
                pull = LC4K_PULL_KEEPER;
            else if (v == "OFF" || v == "NONE" || v == "FLOAT")
                pull = LC4K_PULL_FLOAT;
            if (pull >= 0)
                (ukey == "DEFAULT" ? design.default_pull : signal_of(key).pull) = pull;
        }
    }
}
}  // namespace lc4k
}  // namespace machxl
