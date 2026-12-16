#include "pla_input.hpp"
#include "device_family.hpp"
#include "device_mach5.hpp"
#include "fitter_family.hpp"
#include "fitter_mach5.hpp"
#include "fitter_modern.hpp"
#include "lc4k_design.hpp"
#include "signature.hpp"
#include <algorithm>
#include <cctype>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <stdexcept>
#include <utility>

namespace machxl {
namespace {
std::string upper(std::string text)
{
    for (auto& c : text)
        c = char(std::toupper(static_cast<unsigned char>(c)));
    return text;
}

std::string trimmed(const std::string& text)
{
    const auto first = text.find_first_not_of(" \t\r");
    if (first == std::string::npos)
        return {};
    return text.substr(first, text.find_last_not_of(" \t\r") - first + 1);
}

std::vector<std::string> words(const std::string& text)
{
    std::istringstream in(text);
    std::vector<std::string> result;
    for (std::string word; in >> word;)
        result.push_back(std::move(word));
    return result;
}

unsigned number(const std::string& text, const std::string& what)
{
    if (text.empty() || text.size() > 6 || text.find_first_not_of("0123456789") != std::string::npos)
        throw LogicError("invalid " + what + ": " + text);
    return unsigned(std::stoul(text));
}

const std::set<std::string>& supported_functions()
{
    static const std::set<std::string> functions{"COM",    "REG",    "T",      "G",     "C",        "RE",
                                                 "PR",     "OE",     "XORL",   "XORR",  "XORL_REG", "XORR_REG",
                                                 "XORL_T", "XORR_T", "XORL_G", "XORR_G"};
    return functions;
}

// Other compilers' names for the same functions.
std::string canonical_function(const std::string& function)
{
    static const std::map<std::string, std::string> aliases{
        {"D", "REG"},          {"AR", "RE"},         {"AP", "PR"},           {"L", "G"},
        {"LE", "C"},           {"LH", "C"},          {"XORL_D", "XORL_REG"}, {"XORR_D", "XORR_REG"},
        {"XORL_LE", "XORL_G"}, {"XORR_LE", "XORR_G"}};
    const auto found = aliases.find(function);
    return found == aliases.end() ? function : found->second;
}

// One PIN or NODE record entry: NAME[-]:NUMBER[/PAIR].
void add_pin(Design& design, std::map<std::string, std::size_t>& index, const std::string& entry, bool node)
{
    const auto colon = entry.rfind(':');
    if (colon == std::string::npos || colon == 0)
        throw LogicError("invalid pin record entry: " + entry);
    auto name     = entry.substr(0, colon);
    auto location = entry.substr(colon + 1);
    std::string pair;
    if (const auto slash = location.find('/'); slash != std::string::npos) {
        pair     = location.substr(slash + 1);
        location = location.substr(0, slash);
    }
    Pin pin;
    if (name.back() == '-') {
        pin.inverted = true;
        name.pop_back();
    }
    if (name.empty())
        throw LogicError("invalid pin record entry: " + entry);
    // Supply pins are part of the device, not of the design.
    if (!node && (upper(name) == "GND" || upper(name) == "VCC"))
        return;
    pin.name   = name;
    pin.number = number(location, "pin number");
    pin.node   = node;
    pin.pair   = std::move(pair);
    if (!index.emplace(name, design.pins.size()).second)
        throw LogicError("signal declared twice: " + name);
    design.pins.push_back(std::move(pin));
}

// An output label: NAME[.FUNCTION][-][%].
struct Label
{
    std::string signal, function;
    bool inverted = false, optimized = false;
};
Label split_label(const std::string& text)
{
    Label label;
    auto rest = text;
    while (!rest.empty() && (rest.back() == '-' || rest.back() == '%')) {
        (rest.back() == '-' ? label.inverted : label.optimized) = true;
        rest.pop_back();
    }
    const auto dot = rest.rfind('.');
    label.signal   = dot == std::string::npos ? rest : rest.substr(0, dot);
    label.function = dot == std::string::npos ? "COM" : canonical_function(upper(rest.substr(dot + 1)));
    if (label.signal.empty())
        throw LogicError("invalid output label: " + text);
    return label;
}

// On an ispMACH 4000 part x.LH is the gate of a latch, as in a .tt4
// design: the data of x, x.D or x.REG and its XOR halves, is the data of
// that latch (x.G). The gate itself is x.C. A gate needs latch data.
void read_latch_gates(std::vector<std::string>& outputs)
{
    std::set<std::string> gated;
    for (const auto& output : outputs) {
        auto rest = output;
        while (!rest.empty() && (rest.back() == '-' || rest.back() == '%'))
            rest.pop_back();
        const auto dot = rest.rfind('.');
        if (dot != std::string::npos && upper(rest.substr(dot + 1)) == "LH")
            gated.insert(rest.substr(0, dot));
    }
    if (gated.empty())
        return;
    static const std::map<std::string, std::string> latched{{"REG", "G"},           {"XORL_REG", "XORL_G"},
                                                            {"XORR_REG", "XORR_G"}, {"G", "G"},
                                                            {"XORL_G", "XORL_G"},   {"XORR_G", "XORR_G"}};
    std::set<std::string> with_data;
    for (auto& output : outputs) {
        const auto label = split_label(output);
        const auto found = latched.find(label.function);
        if (!gated.count(label.signal) || found == latched.end())
            continue;
        with_data.insert(label.signal);
        output = label.signal + "." + found->second + (label.inverted ? "-" : "") + (label.optimized ? "%" : "");
    }
    for (const auto& signal : gated)
        if (!with_data.count(signal))
            throw LogicError(signal + ": a latch enable without a D function");
}

// An input that reads the pin or the macrocell of a signal: x.PIN, x.IO,
// x.FB or x.REG. Gives the signal and the read, or nothing for another
// input.
std::optional<std::pair<std::string, InputRead>> split_read(const std::string& input)
{
    const auto dot = input.rfind('.');
    if (dot == std::string::npos || dot == 0)
        return std::nullopt;
    const auto suffix = upper(input.substr(dot + 1));
    if (suffix == "PIN" || suffix == "IO")
        return std::make_pair(input.substr(0, dot), InputRead::Pin);
    if (suffix == "FB" || suffix == "REG")
        return std::make_pair(input.substr(0, dot), InputRead::Macrocell);
    return std::nullopt;
}

// What the outputs of a PLA give a signal.
struct SignalOutputs
{
    bool logic   = false;  // a combinatorial, register or latch function
    bool storage = false;  // a register or a latch
    bool enable  = false;  // an output enable
};

// Gives the inputs of a MACH PLA the names that read what they ask for.
// The pin and the macrocell of an output without an output enable carry
// the same value, and so do both reads of an input pin or a node: such
// reads are the bare name. The MACH 1 to 4 fitters read an output with an
// enable from its pin when it is combinatorial and from its macrocell when
// it has a register or latch, the MACH 5 fitter from its pin. A read of the
// other one adds a node paired with the pin that names its macrocell. On
// MACH 1 to 4 it is an output pair: the node has the functions of the pin
// but the output enable, and the pin of a paired output is read from its
// pad. On MACH 5 the node has no functions and takes the place of the pin.
// Inputs that read the same then become one input. Returns whether
// anything changed.
bool resolve_mach_reads(Design& design, std::map<std::string, std::size_t>& pin_index, PlaText& pla,
                        std::vector<std::string>& inputs, const std::vector<InputRead>& reads,
                        const std::map<std::string, SignalOutputs>& outputs, bool mach5)
{
    if (std::all_of(reads.begin(), reads.end(), [](InputRead read) { return read == InputRead::Signal; }))
        return false;
    const auto node = [&](const std::string& name) {
        return !pin_index.count(name) || design.pins[pin_index.at(name)].node;
    };
    const auto names_taken = [&](const std::string& name) {
        return pin_index.count(name) || outputs.count(name) ||
               std::find(inputs.begin(), inputs.end(), name) != inputs.end();
    };
    // An output pair that the PLA declares names the macrocell already; the
    // bare name of its pin reads the pin.
    std::map<std::string, std::string> macrocell;
    for (const auto& pin : design.pins)
        if (pin.node && !pin.pair.empty() && outputs.count(pin.pair) && outputs.at(pin.pair).logic)
            macrocell[pin.pair] = pin.name;
    const auto declared = macrocell;
    std::set<std::string> split;
    for (std::size_t i = 0; i < inputs.size(); ++i) {
        const auto found = outputs.find(inputs[i]);
        if (reads[i] == InputRead::Signal || found == outputs.end() || !found->second.enable || node(inputs[i]))
            continue;
        // What the bare name reads.
        const auto plain =
            !mach5 && found->second.storage && !declared.count(inputs[i]) ? InputRead::Macrocell : InputRead::Pin;
        if (reads[i] != plain)
            split.insert(inputs[i]);
    }
    for (const auto& name : split) {
        if (macrocell.count(name))
            continue;
        auto node_name = "RN_" + name;
        while (names_taken(node_name))
            node_name += "_";
        Pin pin;
        pin.name            = node_name;
        pin.node            = true;
        pin.pair            = name;
        pin.names_macrocell = true;
        pin_index.emplace(node_name, design.pins.size());
        design.pins.push_back(std::move(pin));
        macrocell[name] = node_name;
        if (mach5)
            continue;
        const auto columns = pla.outputs.size();
        for (std::size_t column = 0; column < columns; ++column) {
            const auto label = split_label(pla.outputs[column]);
            if (label.signal != name || label.function == "OE")
                continue;
            pla.outputs.push_back(node_name + pla.outputs[column].substr(name.size()));
            pla.terms.push_back(pla.terms[column]);
        }
    }
    for (std::size_t i = 0; i < inputs.size(); ++i) {
        const auto found = macrocell.find(inputs[i]);
        if (found == macrocell.end())
            continue;
        const bool plain_macrocell = !mach5 && outputs.at(inputs[i]).storage && !declared.count(inputs[i]);
        if (reads[i] == InputRead::Macrocell || (reads[i] == InputRead::Signal && plain_macrocell))
            inputs[i] = found->second;
    }
    // One column per input: a row that asks for an input to be 0 and 1 is
    // never true.
    std::vector<std::string> merged;
    std::vector<std::size_t> column_of(inputs.size());
    for (std::size_t i = 0; i < inputs.size(); ++i) {
        const auto found = std::find(merged.begin(), merged.end(), inputs[i]);
        column_of[i]     = std::size_t(found - merged.begin());
        if (found == merged.end())
            merged.push_back(inputs[i]);
    }
    if (merged.size() != inputs.size())
        for (auto& rows : pla.terms) {
            std::vector<std::string> kept;
            for (const auto& row : rows) {
                std::string pattern(merged.size(), '-');
                bool never = false;
                for (std::size_t i = 0; i < row.size(); ++i) {
                    auto& value = pattern[column_of[i]];
                    if (row[i] == '-')
                        continue;
                    never |= value != '-' && value != row[i];
                    value = row[i];
                }
                if (!never)
                    kept.push_back(std::move(pattern));
            }
            rows = std::move(kept);
        }
    inputs = std::move(merged);
    return true;
}

// The PLA text of a resolved PLA: the header records of `text`, the nodes
// that the resolution added and the rows.
std::string resolved_text(const std::string& text, const Design& design, const PlaText& pla,
                          const std::vector<std::string>& inputs)
{
    std::string result;
    std::istringstream in(text);
    for (std::string line; std::getline(in, line);)
        if (!line.empty() && line[0] == '#')
            result += line + '\n';
    for (const auto& pin : design.pins)
        if (pin.names_macrocell)
            result += "#AMD NODE 1 " + pin.name + ":0/" + pin.pair + '\n';
    result += ".i " + std::to_string(inputs.size()) + "\n.o " + std::to_string(pla.outputs.size()) + "\n.type f\n.ilb";
    for (const auto& input : inputs)
        result += ' ' + input;
    result += "\n.ob";
    for (const auto& output : pla.outputs)
        result += ' ' + output;
    std::size_t rows = 0;
    for (const auto& column : pla.terms)
        rows += column.size();
    result += "\n.p " + std::to_string(rows) + '\n';
    for (std::size_t column = 0; column < pla.terms.size(); ++column)
        for (const auto& pattern : pla.terms[column]) {
            std::string mask(pla.outputs.size(), '0');
            mask[column] = '1';
            result += pattern + ' ' + mask + '\n';
        }
    return result + ".e\n";
}

ExprPtr cover(const std::vector<std::string>& inputs, const std::vector<std::string>& patterns)
{
    ExprPtr sum;
    for (const auto& pattern : patterns) {
        ExprPtr product;
        for (std::size_t i = 0; i < pattern.size(); ++i) {
            if (pattern[i] == '-')
                continue;
            auto literal = make_identifier(inputs[i]);
            if (pattern[i] == '0')
                literal = make_not(std::move(literal));
            product = product ? make_binary(ExprKind::And, std::move(product), std::move(literal))
                              : std::move(literal);
        }
        if (!product)
            product = make_constant(true);
        sum = sum ? make_binary(ExprKind::Or, std::move(sum), std::move(product)) : std::move(product);
    }
    if (sum)
        return sum;
    return make_constant(false);
}
}  // namespace

MachfitrPla read_machfitr_pla(const std::string& text)
{
    MachfitrPla result;
    auto& design = result.design;
    result.text  = text;
    std::map<std::string, std::size_t> pin_index;
    std::string body;
    std::string original_device;
    std::istringstream in(text);
    for (std::string line; std::getline(in, line);) {
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        if (line.compare(0, 5, "#AMD ") != 0) {
            if (line.compare(0, 12, "#$ PROPERTY ") == 0)
                result.properties.push_back(trimmed(line.substr(12)));
            else if (line.empty() || line[0] != '#')
                body += line + '\n';
            continue;
        }
        const auto record = words(line.substr(5));
        if (record.empty())
            continue;
        const auto key   = upper(record[0]);
        const auto value = trimmed(line.substr(line.find(record[0], 5) + record[0].size()));
        if (key == "DEVICE") {
            if (record.size() != 2)
                throw LogicError("invalid DEVICE record");
            original_device     = record[1];
            result.device_label = record[1];
            design.device       = upper(record[1]);
        } else if (key == "CHIP") {
            design.chip = value;
        } else if (key == "JED_FILE") {
            result.jedec_file = value;
        } else if (key == "SIGNATURE") {
            design.signature = value;
        } else if (key == "TITLE" || key == "PATTERN" || key == "REVISION" || key == "AUTHOR" || key == "COMPANY" ||
                   key == "DATE") {
            design.metadata[key] = value;
        } else if (key == "PIN" || key == "NODE") {
            if (record.size() < 2)
                throw LogicError("invalid " + key + " record");
            const auto count = number(record[1], key + " count");
            if (count != record.size() - 2)
                throw LogicError(key + " record count does not match its entries");
            for (std::size_t i = 2; i < record.size(); ++i)
                add_pin(design, pin_index, record[i], key == "NODE");
        } else if (key == "GROUP") {
            if (record.size() < 3 || number(record[1], "GROUP count") != record.size() - 2)
                throw LogicError("invalid GROUP record");
            auto name = record[2];
            // Block constraints carry the bare block letter.
            if (name.size() == 1 && std::isalpha(static_cast<unsigned char>(name[0])))
                name = "MACH_SEG_" + upper(name);
            design.groups.emplace_back(std::move(name), std::vector<std::string>(record.begin() + 3, record.end()));
        }
        // FILENAME, MODULE, JEDECFILE, COMMAND and other records do not
        // affect fitting.
    }
    if (design.device.empty())
        throw LogicError("PLA has no DEVICE record");
    // A MACH 5 part is named by its ordering part number, or by its device
    // and family.
    const bool mach5 = mach5_select(design.device).part;
    const bool lc4k  = !mach5 && lc4k::select_part(design.device).has_value();
    try {
        if (!mach5 && !lc4k)
            mach_device_layout(design.device);
    } catch (const std::invalid_argument&) {
        throw LogicError("unsupported device " + original_device);
    }
    std::istringstream directives(body);
    std::string token;
    std::vector<std::string> tokens;
    while (directives >> token)
        tokens.push_back(std::move(token));
    auto parsed = parse_pla_text(body);
    if (parsed.malformed)
        throw LogicError("malformed PLA rows or labels");
    // .phase must not complement any output; the fitter labels carry the
    // polarity instead.
    for (std::size_t i = 0; i + 1 < tokens.size(); ++i) {
        if (tokens[i] == ".phase" && tokens[i + 1].find_first_not_of('1') != std::string::npos)
            throw LogicError("complemented .phase outputs are not supported");
        if (tokens[i] == ".type" && tokens[i + 1] != "f")
            throw LogicError("only .type f PLAs are supported");
    }
    if (parsed.outputs.empty())
        throw LogicError("PLA has no outputs");
    if (lc4k)
        read_latch_gates(parsed.outputs);
    // x.PIN and x.IO read the pin of x, x.FB and x.REG its macrocell.
    // Another dotted input such as q0.R names the signal q0_R. Signals that
    // only the PLA names are floating nodes.
    std::map<std::string, SignalOutputs> outputs;
    for (const auto& output : parsed.outputs) {
        const auto label     = split_label(output);
        auto& signal         = outputs[label.signal];
        const auto& f        = label.function;
        const bool exclusive = f.compare(0, 3, "XOR") == 0;
        if (f == "COM" || f == "REG" || f == "T" || f == "G" || exclusive) {
            signal.logic = true;
            signal.storage |= f == "REG" || f == "T" || f == "G" || (exclusive && f.size() > 4);
        }
        signal.enable |= f == "OE";
    }
    auto inputs = std::move(parsed.inputs);
    std::vector<InputRead> reads(inputs.size(), InputRead::Signal);
    const auto known = [&](const std::string& name) { return pin_index.count(name) || outputs.count(name); };
    for (std::size_t i = 0; i < inputs.size(); ++i) {
        auto& input      = inputs[i];
        auto underscored = input;
        std::replace(underscored.begin(), underscored.end(), '.', '_');
        // x.FB names a signal x_FB that the PLA has, as other dotted inputs do.
        if (const auto read = split_read(input); read && known(read->first) && !known(underscored)) {
            const auto& [signal, kind] = *read;
            const bool node            = !pin_index.count(signal) || design.pins[pin_index.at(signal)].node;
            if (kind == InputRead::Macrocell && (!outputs.count(signal) || !outputs.at(signal).logic))
                throw LogicError("input " + input + " reads the macrocell of " + signal + ", which has no logic");
            if (kind == InputRead::Pin && node)
                throw LogicError("input " + input + " reads the pin of the node " + signal);
            input    = signal;
            reads[i] = kind;
        } else
            input = std::move(underscored);
    }
    if (!lc4k && resolve_mach_reads(design, pin_index, parsed, inputs, reads, outputs, mach5)) {
        result.text = resolved_text(text, design, parsed, inputs);
        reads.assign(inputs.size(), InputRead::Signal);
    }
    for (const auto& output : parsed.outputs) {
        const auto signal = split_label(output).signal;
        if (!pin_index.count(signal)) {
            Pin node;
            node.name = signal;
            node.node = true;
            pin_index.emplace(signal, design.pins.size());
            design.pins.push_back(std::move(node));
        }
    }
    for (const auto& input : inputs)
        if (!pin_index.count(input))
            throw LogicError("input " + input + " is not a declared pin or node");
    std::set<std::string> written;
    for (std::size_t column = 0; column < parsed.outputs.size(); ++column) {
        const auto label = split_label(parsed.outputs[column]);
        // MACH 5 registers have a clock enable.
        if (!supported_functions().count(label.function) && !((mach5 || lc4k) && label.function == "CE"))
            throw LogicError("Extension ." + label.function + " is not supported for '.ob'");
        if (!pin_index.count(label.signal))
            throw LogicError("output " + label.signal + " is not a declared pin or node");
        if (!written.insert(label.signal + "." + label.function).second)
            throw LogicError("output written twice: " + parsed.outputs[column]);
        auto& pin = design.pins[pin_index.at(label.signal)];
        if (label.function == "REG" || label.function == "T" || label.function == "G") {
            pin.registered       = true;
            pin.latched          = label.function == "G";
            pin.storage_declared = true;
        }
        Equation equation;
        equation.signal     = label.signal;
        equation.function   = label.function;
        equation.inverted   = label.inverted;
        equation.minimize   = false;
        equation.expression = cover(inputs, parsed.terms[column]);
        design.equations.push_back(std::move(equation));
    }
    if (design.chip.empty())
        design.chip = design.metadata.count("TITLE") ? design.metadata.at("TITLE") : std::string{};
    result.pla         = FitterPla{std::move(inputs), std::move(parsed.outputs), std::move(parsed.terms)};
    result.input_reads = std::move(reads);
    for (auto& output : result.pla.outputs) {
        const auto label = split_label(output);
        output = label.signal + (label.function == "COM" ? "" : "." + label.function) + (label.inverted ? "-" : "") +
                 (label.optimized ? "%" : "");
    }
    return result;
}

MachfitrOptions parse_machfitr_options(const std::vector<std::string>& args)
{
    MachfitrOptions result;
    auto& f                          = result.fitting;
    f.balanced_partition             = false;
    f.spread_placement               = false;
    f.iterate_partition              = false;
    f.ground_implicit_controls       = false;
    f.zero_hold_time                 = false;
    f.product_term_clocks            = false;
    f.reduce_global_clocks           = 0;
    f.runtime_quarters               = 0;
    f.source_route_limit             = 4096;
    f.automatic_input_pairing        = true;
    f.automatic_legacy_input_pairing = true;
    for (std::size_t i = 0; i < args.size(); ++i) {
        const auto arg   = upper(args[i]);
        const auto value = [&](const std::string& prefix) {
            return number(args[i].substr(prefix.size()), prefix + " value");
        };
        if (arg == "+R")
            f.iterate_partition = true;
        else if (arg == "+S")
            f.balanced_partition = true;
        else if (arg == "+SH" || arg == "-SH")
            f.zero_hold_time = arg == "-SH";  // +sh (the default): nonzero input register hold time
        else if (arg == "+PU" || arg == "-PU")
            f.pull_up = arg == "+PU";  // Not a MACHFITR option: pull-up instead of bus hold
        else if (arg == "+E")
            f.ground_implicit_controls = true;
        else if (arg == "+G" || arg == "-G")
            f.product_term_clocks = arg == "-G";
        else if (arg == "+C" || arg == "-C")
            result.set_reset_compatibility = arg == "+C";
        else if (arg == "-T")
            f.automatic_input_pairing = f.automatic_legacy_input_pairing = false;
        else if (arg == "+H" || arg == "-H")
            result.help = true;
        else if (arg == "--COMPATIBILITY")
            result.compatibility = true;
        else if (arg == "--SAVE-PLACEMENT") {
            if (++i == args.size())
                throw LogicError("--save-placement requires a file name");
            result.placement_output = args[i];
        } else if (arg == "--FITTER-REPORTS") {
            if (++i == args.size())
                throw LogicError("--fitter-reports requires a directory");
            result.fitter_reports = args[i];
        } else if (arg == "-LOG") {
            if (++i == args.size())
                throw LogicError("-log requires a file name");
            result.log_file = args[i];
        } else if (arg == "+P") {
            if (i + 1 < args.size() && args[i + 1][0] != '+' && args[i + 1][0] != '-' &&
                args[i + 1].find('=') == std::string::npos)
                result.placement_file = args[++i];
            f.use_saved_placement = true;
        } else if (arg.compare(0, 2, "J=") == 0)
            f.reduce_global_clocks = value("j=");
        else if (arg.compare(0, 2, "L=") == 0)
            f.runtime_quarters = value("l=");
        else if (arg.compare(0, 2, "X=") == 0) {
            const auto bits    = value("x=");
            f.spread_placement = bits & 524288;
            if ((bits & 18434) == 18434)
                f.source_route_limit = 2;
        } else if (arg.compare(0, 2, "U=") == 0 || arg.compare(0, 2, "Z=") == 0)
            throw LogicError("option " + args[i] + " is not supported");
        else
            throw LogicError("unknown option " + args[i]);
    }
    return result;
}

FuseImage fit_machfitr_pla(const MachfitrPla& input, const MachfitrOptions& options)
{
    auto fitting = options.fitting;
    OptimizerOptions optimizer;
    optimizer.external_best_polarity = options.set_reset_compatibility;
    fitting.supplied_pla             = std::make_shared<FitterPla>(input.pla);
    fitting.supplied_pla_text        = input.text;
    auto design                      = input.design;
    design.dos_compatibility         = options.compatibility;
    const auto& device               = design.device;
    if (mach5_select(device).part)
        return fit_mach5_placed(design, fitting);
    if (fitting.used_placement)
        throw LogicError("--save-placement writes the placement of a MACH 5 fit only");
    if (fitting.mach5_report)
        throw LogicError("--fitter-reports writes the report of a MACH 5 fit only when the input is a PLA");
    const auto die                   = mach_die(device);
    const bool modern =
        die == "MACH355" || die == "MACH435" || die == "MACH445" || die == "MACH446" || die == "MACH465";
    auto image = device == "MACH111" ? fit_mach111_fixed(design, optimizer, fitting)
                 : modern            ? fit_mach_modern(design, optimizer, fitting)
                                     : fit_mach_family_fixed(design, optimizer, fitting);
    // A logical device's fit is written for its physical die, like the
    // original's, which names that die.
    if (image.device == design.device)
        image.device_label = input.device_label;
    apply_signature(image, input.design.signature);
    return image;
}
}  // namespace machxl
