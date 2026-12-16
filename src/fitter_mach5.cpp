#include "fitter_mach5.hpp"

#include "device_mach5.hpp"
#include "fitter_mach5_alloc.hpp"
#include "fitter_mach5_place.hpp"
#include "fitter_mach5_report.hpp"
#include "fitter_mach5_route.hpp"
#include "fitter_mach5_simulation.hpp"
#include "logic.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <initializer_list>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace machxl {
namespace {
using Literal = Mach5Physical::Literal;
using Term    = Mach5Physical::Term;

constexpr unsigned cells         = Mach5DeviceLayout::cells_per_block;
constexpr unsigned array_inputs  = Mach5DeviceLayout::inputs_per_block;
constexpr unsigned control_terms = Mach5DeviceLayout::control_terms;
constexpr unsigned cluster_terms = Mach5DeviceLayout::terms_per_cluster;
// Rows of a block that hold product terms: the control terms, then the
// terms of the clusters.
constexpr unsigned term_rows = control_terms + cells * cluster_terms;

const std::array<const char*, control_terms> control_names{"OE0", "OE1", "RI0", "RI1", "RI2",
                                                           "CK0", "CK1", "CK2", "CK3"};
constexpr unsigned row_oe0 = 0, row_ri0 = 2, row_ri2 = 4, row_ck0 = 5, row_ck1 = 6, row_ck2 = 7, row_ck3 = 8;

std::string upper(std::string text)
{
    for (auto& c : text)
        c = char(std::toupper(static_cast<unsigned char>(c)));
    return text;
}

std::string block_name(unsigned block)
{
    return std::to_string(block / Mach5DeviceLayout::blocks_per_segment) +
           char('A' + block % Mach5DeviceLayout::blocks_per_segment);
}

std::string row_name(unsigned row)
{
    if (row < control_terms)
        return control_names[row];
    return std::to_string((row - control_terms) / cluster_terms) + "." +
           std::to_string((row - control_terms) % cluster_terms);
}

// One record of the placement: its kind in upper case and its fields.
struct Record
{
    unsigned line = 0;
    std::string kind;
    std::vector<std::string> fields;
    std::string chosen;  // the text of a record that the fitter chose itself

    // Line 0 is a location that the PLA gives a signal.
    [[noreturn]] void fail(const std::string& message) const
    {
        throw LogicError((!chosen.empty() ? "record chosen by the fitter (" + chosen + ")"
                          : line          ? "placement line " + std::to_string(line)
                                          : std::string("PLA location")) +
                         ": " + message);
    }
    // A field that is a number below `limit`.
    unsigned number(std::size_t field, unsigned limit, const std::string& what) const
    {
        const auto& text = fields[field];
        if (text.empty() || text.size() > 6 || text.find_first_not_of("0123456789") != std::string::npos ||
            std::stoul(text) >= limit)
            fail("no " + what + " " + text);
        return unsigned(std::stoul(text));
    }
    // A field that is one of `words`, letter case ignored: its index.
    unsigned word(std::size_t field, const std::vector<std::string>& words) const
    {
        const auto found = std::find(words.begin(), words.end(), upper(fields[field]));
        if (found == words.end())
            fail("unknown word " + fields[field]);
        return unsigned(found - words.begin());
    }
};

// The record kinds with their number of fields. Pin and Node are the
// records of the other families' placements, where a word for the kind of
// macrocell can follow the signal; it is not used.
const std::map<std::string, std::pair<unsigned, unsigned>>& record_kinds()
{
    static const std::map<std::string, std::pair<unsigned, unsigned>> kinds{
        {"PIN", {2, 3}},   {"NODE", {2, 3}},    {"POWER", {2, 2}},   {"SLEW", {2, 2}}, {"PINCLOCK", {3, 3}},
        {"CLOCK", {3, 3}}, {"CONTROL", {3, 3}}, {"CLUSTER", {3, 3}}, {"TERM", {4, 4}}, {"INPUT", {4, 4}},
        {"FEED", {4, 4}},  {"DRIVE", {4, 4}},   {"LISTEN", {4, 4}}};
    return kinds;
}

// A record a line; a semicolon starts a comment. Unlike the placements of
// the other families, which are reports with records in them, every line
// must be a record: a misspelt kind would otherwise leave a choice open.
std::vector<Record> read_records(const std::string& text)
{
    std::vector<Record> records;
    std::istringstream in(text);
    unsigned number = 0;
    for (std::string line; std::getline(in, line);) {
        ++number;
        std::istringstream words(line.substr(0, line.find(';')));
        Record record;
        record.line = number;
        if (!(words >> record.kind))
            continue;
        for (std::string field; words >> field;)
            record.fields.push_back(std::move(field));
        auto canonical  = upper(record.kind);
        const auto kind = record_kinds().find(canonical);
        if (kind == record_kinds().end())
            record.fail("unknown placement record " + record.kind);
        if (record.fields.size() < kind->second.first || record.fields.size() > kind->second.second)
            record.fail("malformed " + record.kind + " record");
        record.kind = std::move(canonical);
        records.push_back(std::move(record));
    }
    return records;
}

// An output column of the PLA: one function of a signal.
struct Function
{
    int column    = -1;     // -1: the design has no such function
    bool inverted = false;  // the rows cover the complement
    std::string label;
    bool present() const { return column >= 0; }
};

enum class Storage
{
    None,  // an input
    Combinatorial,
    Register,
    Latch
};

struct Signal
{
    std::string name;
    bool declared_node = false;
    // Place.
    unsigned pin  = 0;      // package pin, 0 for none
    int clock_pin = -1;     // which clock pin that is
    int pad       = -1;     // 16 * block + pad of an I/O pin
    int cell      = -1;     // 16 * block + macrocell of the logic
    bool node     = false;  // placed by a Node record
    // Logic reads the signal through the pad of its macrocell, which has no
    // pin signal: the macrocell must drive that pad.
    bool pad_read = false;
    // A node that names the macrocell of a pin with an output enable, for
    // the logic that reads that macrocell apart from the pin: the signal
    // whose macrocell it is, or -1. It has the place of that signal.
    int macrocell_of = -1;
    // Logic.
    Storage storage = Storage::None;
    Function data, exclusive, clock, enable, reset, preset, output_enable;
    std::vector<bool> placed_terms;  // the terms of `data` that have a row
    // Choices of the placement.
    int clock_line     = -1;  // Clock: a clock line that is a clock pin
    int clock_term     = -1;  // Control: CK0 or CK3 as the clock, 0 or 3
    int enable_term    = -1;  // Control: CK0 to CK3 as the clock enable, 0-3
    int latch_term     = -1;  // Control: RI2 as the latch enable, 0
    int set_reset_line = -1;  // Control: RI0 to RI2, 0-2
    int output_term    = -1;  // Control: OE0 or OE1, 0-1
};

// What a row of the AND array has to hold.
struct Content
{
    enum Kind
    {
        Free,   // nothing asks for the row
        Blank,  // logic 1: every fuse intact
        Zero,   // constant 0
        Product
    };
    Kind kind = Free;
    Term term{};
    std::string user;  // what asked for it
};

bool blank(const Term& term)
{
    return std::all_of(term.begin(), term.end(), [](Literal literal) { return literal == Literal::DontCare; });
}

bool same(const Content& a, const Content& b)
{
    return a.kind == b.kind && (a.kind != Content::Product || a.term == b.term);
}

// A T register toggles when its function is true: it is a D register fed
// by the XOR of that function with its own output. The T function stays
// the sum of the macrocell and the XOR term reads the output of the
// register, which becomes an input of the PLA if it is none yet. The pin
// of a register with an output enable shows that output only while it is
// enabled: such a register reads its macrocell through the node that
// names it, which is added to `design` if it has none.
FitterPla without_toggles(const FitterPla& given, Design& design)
{
    FitterPla pla           = given;
    const std::size_t count = pla.outputs.size();
    const auto feedback_of  = [&](const std::string& name) -> std::string {
        const auto pin = std::find_if(design.pins.begin(), design.pins.end(),
                                      [&](const Pin& item) { return item.name == name; });
        if (pin == design.pins.end() || pin->node ||
            std::none_of(given.outputs.begin(), given.outputs.end(), [&](const std::string& label) {
                auto bare = label;
                while (!bare.empty() && (bare.back() == '-' || bare.back() == '%'))
                    bare.pop_back();
                return bare == name + ".OE";
            }))
            return name;
        for (const auto& other : design.pins)
            if (other.names_macrocell && other.pair == name)
                return other.name;
        auto node_name = "RN_" + name;
        const auto taken = [&](const std::string& candidate) {
            return std::any_of(design.pins.begin(), design.pins.end(),
                               [&](const Pin& item) { return item.name == candidate; }) ||
                   std::find(pla.inputs.begin(), pla.inputs.end(), candidate) != pla.inputs.end();
        };
        while (taken(node_name))
            node_name += "_";
        Pin node;
        node.name            = node_name;
        node.node            = true;
        node.pair            = name;
        node.names_macrocell = true;
        design.pins.push_back(std::move(node));
        return node_name;
    };
    for (std::size_t column = 0; column < count; ++column) {
        auto label = pla.outputs[column];
        std::string marks;
        while (!label.empty() && (label.back() == '-' || label.back() == '%')) {
            marks.insert(marks.begin(), label.back());
            label.pop_back();
        }
        const auto dot = label.rfind('.');
        if (dot == std::string::npos || label.substr(dot + 1) != "T")
            continue;
        const auto name   = label.substr(0, dot);
        const auto source = feedback_of(name);
        const auto input = std::size_t(std::find(pla.inputs.begin(), pla.inputs.end(), source) - pla.inputs.begin());
        if (input == pla.inputs.size()) {
            pla.inputs.push_back(source);
            for (auto& rows : pla.terms)
                for (auto& pattern : rows)
                    pattern.push_back('-');
        }
        std::string feedback(pla.inputs.size(), '-');
        feedback[input]     = '1';
        pla.outputs[column] = name + ".XORR_REG" + marks;
        pla.outputs.push_back(name + ".XORL_REG" + marks);
        pla.terms.emplace_back();
        pla.terms.back().push_back(std::move(feedback));
    }
    return pla;
}

class PlacedFit
{
   public:
    PlacedFit(const Design& design, const FitterPla& pla, const Mach5Selection& selection)
        : design_(design),
          pla_(pla),
          layout_(mach5_device_layout(selection.part->device)),
          physical_(empty_mach5(layout_)),
          rows_(std::size_t(layout_.blocks()) * term_rows),
          cell_owner_(layout_.macrocells, -1),
          pad_owner_(layout_.macrocells, -1),
          cluster_owner_(layout_.macrocells, -1),
          input_signal_(std::size_t(layout_.blocks()) * array_inputs, -1),
          element_used_(std::size_t(layout_.blocks()) * Mach5DeviceLayout::elements_per_block, false),
          element_read_(std::size_t(layout_.blocks()) * Mach5DeviceLayout::elements_per_block, false),
          pin_clock_(std::size_t(layout_.blocks()) * 3, -1),
          power_line_(layout_.blocks(), 0),
          slew_set_(layout_.macrocells, false)
    {
        read_design();
    }

    Mach5Physical run(std::vector<Record> records)
    {
        const auto apply_kinds = [&](const std::vector<Record>& list, std::initializer_list<const char*> kinds) {
            for (const auto& record : list)
                if (std::find(kinds.begin(), kinds.end(), record.kind) != kinds.end())
                    apply(record);
        };
        // The routes name signals by their place, and an array input is
        // checked against the lines that the routes lay.
        const auto lay_routes = [&](const std::vector<Record>& list) {
            apply_kinds(list, {"FEED", "DRIVE", "LISTEN"});
            check_routes();
            apply_kinds(list, {"INPUT"});
        };
        // A placement that states no route leaves the routes to the fitter.
        const bool routes = std::any_of(records.begin(), records.end(), [](const Record& record) {
            return record.kind == "FEED" || record.kind == "DRIVE" || record.kind == "LISTEN" || record.kind == "INPUT";
        });
        // Places first.
        apply_kinds(records, {"PIN", "NODE"});
        place_logic();
        placed_ = true;
        if (routes)
            lay_routes(records);
        // The clusters, the control terms and the clock lines: what the
        // placement states, then what it leaves to the fitter, which
        // chooses from the places and from the stated records.
        apply_kinds(records, {"CLUSTER", "PINCLOCK"});
        apply_kinds(records, {"CLOCK", "CONTROL", "POWER", "SLEW"});
        const auto chosen = allocate(records, routes);
        apply_kinds(chosen, {"CLUSTER", "PINCLOCK"});
        apply_kinds(chosen, {"CLOCK", "CONTROL"});
        records.insert(records.end(), chosen.begin(), chosen.end());
        // The routes come after that: the router has to know which
        // registers take their clock from a product term.
        if (!routes)
            lay_routes(route(records));
        // The product terms last: they read their inputs through the routes.
        apply_kinds(records, {"TERM"});
        // The logic of every macrocell, then the fill of the resources
        // that no logic uses.
        build_logic();
        park();
        fill_clusters();
        electrical();
        fill_pin_clocks();
        write_rows();
        return physical_;
    }

    // The records that the fitter chose itself, as a placement states
    // them, each group under a comment line; empty when the placement left
    // nothing open.
    const std::string& chosen() const { return chosen_; }

    // What the fitter report tells about the fit: every signal with its
    // place and its logic, and with `routed`, for a finished fit, the lines
    // and array inputs in use.
    Mach5ReportData report(bool routed = true) const
    {
        Mach5ReportData data;
        data.layout   = &layout_;
        data.clusters = cluster_owner_;
        data.array_inputs.assign(input_signal_.size(), -1);
        data.input_lines.assign(input_signal_.size(), -1);
        data.lines.assign(layout_.segments, {});
        if (routed) {
            data.array_inputs = input_signal_;
            data.long_lines   = unsigned(long_lines_.size());
            // An array input that is not on its local source reads the
            // line of its select.
            std::set<std::pair<unsigned, unsigned>> read;  // (segment, line)
            for (unsigned b = 0; b < layout_.blocks(); ++b)
                for (unsigned i = 0; i < array_inputs; ++i)
                    if (input_signal_[std::size_t(b) * array_inputs + i] >= 0 &&
                        !element_read_[std::size_t(b) * Mach5DeviceLayout::elements_per_block + i]) {
                        const auto line = layout_.level1_line(b, i, physical_.blocks[b].level1_selects[i]);
                        read.emplace(b / Mach5DeviceLayout::blocks_per_segment, line);
                        data.input_lines[std::size_t(b) * array_inputs + i] = int(line);
                    }
            for (const auto& entry : lines_) {
                Mach5ReportData::Line line;
                line.signal    = entry.second.signal;
                line.read      = read.count(entry.first) != 0;
                line.number    = entry.first.second;
                line.source    = entry.second.source;
                line.long_line = entry.second.from;
                data.lines[entry.first.first].push_back(line);
            }
            for (const auto& entry : long_lines_)
                data.long_line_list.push_back(
                    {entry.first, entry.second.signal, entry.second.segment, entry.second.line});
        }
        data.pin_clocks = pin_clock_;
        for (unsigned b = 0; b < layout_.blocks(); ++b)
            data.power.push_back(physical_.blocks[b].power);
        std::vector<int> column_signal;  // the signal of each input of the PLA
        for (const auto& name : pla_.inputs) {
            const auto found = index_.find(name);
            column_signal.push_back(found == index_.end() ? -1 : found->second);
        }
        for (std::size_t n = 0; n < signals_.size(); ++n) {
            const auto& signal = signals_[n];
            Mach5ReportSignal entry;
            entry.name          = signal.name;
            entry.pin           = signal.pin;
            entry.clock_pin     = signal.clock_pin;
            entry.pad           = signal.pad;
            entry.cell          = signal.cell;
            entry.node          = signal.node;
            entry.assigned      = !design_.pins[n].node && design_.pins[n].number != 0;
            entry.output_enable = signal.output_enable.present();
            entry.clock_line    = signal.clock_line;
            entry.clock_term    = signal.clock_term;
            entry.enable_term   = signal.enable_term;
            entry.latch_term    = signal.latch_term;
            entry.set_reset     = signal.set_reset_line;
            entry.output_term   = signal.output_term;
            std::vector<bool> read(signals_.size(), false);
            for (const auto* function : {&signal.data, &signal.exclusive, &signal.clock, &signal.enable, &signal.reset,
                                         &signal.preset, &signal.output_enable}) {
                if (function->present())
                    for (const auto& pattern : pla_.terms[std::size_t(function->column)])
                        for (std::size_t i = 0; i < pattern.size() && i < column_signal.size(); ++i)
                            if (pattern[i] != '-' && column_signal[i] >= 0 && !read[std::size_t(column_signal[i])]) {
                                read[std::size_t(column_signal[i])] = true;
                                entry.reads.push_back(column_signal[i]);
                            }
                // The sum and the XOR term are the data of the macrocell.
                if (function == &signal.exclusive)
                    entry.data_reads = entry.reads;
            }
            if (signal.storage != Storage::None && signal.data.present()) {
                entry.terms = unsigned(pla_.terms[std::size_t(signal.data.column)].size());
                // A register toggles when its XOR term is its own output.
                bool toggles = false;
                if (signal.exclusive.present()) {
                    const auto& terms = pla_.terms[std::size_t(signal.exclusive.column)];
                    entry.terms += unsigned(terms.size());
                    entry.xor_terms = unsigned(terms.size());
                    toggles         = !signal.exclusive.inverted && terms.size() == 1;
                    for (std::size_t i = 0; toggles && i < terms[0].size(); ++i)
                        toggles = column_signal[i] == int(n) ? terms[0][i] == '1' : terms[0][i] == '-';
                }
                entry.kind = signal.storage == Storage::Combinatorial ? Mach5ReportSignal::Kind::Combinatorial
                             : signal.storage == Storage::Latch       ? Mach5ReportSignal::Kind::Latch
                             : toggles                                ? Mach5ReportSignal::Kind::Toggle
                                                                      : Mach5ReportSignal::Kind::Register;
                if (signal.cell >= 0)
                    entry.slow =
                        !physical_.blocks[unsigned(signal.cell) / cells].fast_slew[unsigned(signal.cell) % cells];
            }
            if (signal.pad >= 0 && routed) {
                const auto element = unsigned(signal.pad) / cells * Mach5DeviceLayout::elements_per_block + cells +
                                     unsigned(signal.pad) % cells;
                entry.pad_read = element_read_[element] || element_used_[element];
            }
            data.signals.push_back(std::move(entry));
        }
        return data;
    }

    // Whether every signal has its place: run() got past the places.
    bool placed() const { return placed_; }

    // What the report of a refused fit tells: the design, and the places
    // as far as they are set. No route says which pins are read back: a
    // pin with an output enable is, when logic reads it.
    Mach5ReportData known() const
    {
        auto data = report(false);
        std::vector<bool> read(signals_.size(), false);
        for (const auto& entry : data.signals)
            for (const int source : entry.reads)
                read[std::size_t(source)] = true;
        for (std::size_t n = 0; n < signals_.size(); ++n)
            if (!signals_[n].node && signals_[n].output_enable.present() && read[n])
                data.signals[n].pad_read = true;
        return data;
    }

    // The work that the router may spend on this fit.
    void limit_routing(const Mach5RouteLimits& limits) { route_limits_ = limits; }

    // The places that the placement and the PLA state, and nothing else of
    // a fit. True when they leave a signal with logic, or a signal that
    // logic reads, without a place.
    bool state_places(const std::vector<Record>& records)
    {
        for (const auto& record : records)
            if (record.kind == "PIN" || record.kind == "NODE")
                apply(record);
        place_locations();
        check_clock_enables(records);
        std::vector<bool> needed(signals_.size(), false);
        for (std::size_t n = 0; n < signals_.size(); ++n)
            needed[n] = signals_[n].data.present();
        for (const auto& rows : pla_.terms)
            for (const auto& pattern : rows)
                for (std::size_t column = 0; column < pattern.size(); ++column)
                    if (pattern[column] != '-')
                        needed[std::size_t(index_.at(pla_.inputs[column]))] = true;
        for (std::size_t n = 0; n < signals_.size(); ++n)
            if (needed[n] && !signals_[n].pin && !signals_[n].node)
                return true;
        return false;
    }

    // A clock enable is a term of a block's clock generator that gates a
    // clock pin on its way to a clock line. A clock line that is a product
    // term is that term and nothing else, so a register with a clock enable
    // needs a clock pin as its clock: one signal that is an input and that
    // no place keeps off the clock pins.
    void check_clock_enables(const std::vector<Record>& records) const
    {
        const std::string reason = ": a register on a product-term clock has no clock enable; ";
        for (const auto& signal : signals_) {
            if (signal.storage != Storage::Register || !signal.enable.present())
                continue;
            const auto& rows     = terms(signal.clock);
            std::size_t literals = 0, column = 0;
            if (rows.size() == 1)
                for (std::size_t i = 0; i < rows.front().size(); ++i)
                    if (rows.front()[i] != '-') {
                        ++literals;
                        column = i;
                    }
            if (signal.clock.inverted || literals != 1)
                throw LogicError(signal.name + reason + "its clock is not one signal without a complement mark");
            const auto& clock = signals_[std::size_t(index_.at(pla_.inputs[column]))];
            if (clock.data.present() || clock.macrocell_of >= 0)
                throw LogicError(signal.name + reason + "its clock " + clock.name + " is not an input");
            if (clock.pin && clock.clock_pin < 0)
                throw LogicError(signal.name + reason + "its clock " + clock.name + " is on pin " +
                                 layout_.pin_name(clock.pin) + ", which is not a clock pin");
        }
        for (const auto& record : records) {
            if (record.kind != "CONTROL" || record.fields.size() < 3)
                continue;
            const auto dot = record.fields[2].rfind('.');
            if (dot == std::string::npos || upper(record.fields[2].substr(dot + 1)) != "C")
                continue;
            const auto found = index_.find(record.fields[2].substr(0, dot));
            if (found != index_.end() && signals_[std::size_t(found->second)].enable.present())
                record.fail(signals_[std::size_t(found->second)].name + reason +
                            "the record makes its clock a product term");
        }
    }

    // The design as the placer takes it, after state_places(): every
    // signal with what its product terms read and with the place that is
    // stated for it.
    std::vector<Mach5PlaceSignal> place_signals() const
    {
        std::vector<Mach5PlaceSignal> result(signals_.size());
        std::vector<bool> is_read(signals_.size(), false);
        // A node that names the macrocell of a pin is read at the place of
        // that pin.
        const auto read = [&](const Function& function, std::vector<unsigned>& into) {
            for (const auto& pattern : terms(function))
                for (std::size_t column = 0; column < pattern.size(); ++column)
                    if (pattern[column] != '-') {
                        const auto& source = signals_[std::size_t(index_.at(pla_.inputs[column]))];
                        into.push_back(unsigned(source.macrocell_of >= 0 ? source.macrocell_of : number_of(source)));
                    }
            std::sort(into.begin(), into.end());
            into.erase(std::unique(into.begin(), into.end()), into.end());
            for (const unsigned signal : into)
                is_read[signal] = true;
        };
        for (std::size_t n = 0; n < signals_.size(); ++n) {
            const auto& signal = signals_[n];
            auto& placed       = result[n];
            placed.name        = signal.name;
            placed.pin         = !signal.declared_node;
            placed.logic       = signal.data.present();
            placed.fixed_pin   = signal.pin;
            placed.fixed_cell  = signal.node ? signal.cell : -1;
            if (!placed.logic)
                continue;
            placed.terms = unsigned(terms(signal.data).size());
            for (const auto* function : {&signal.data, &signal.exclusive, &signal.enable, &signal.reset, &signal.preset,
                                         &signal.output_enable})
                read(*function, placed.reads);
            read(signal.clock, placed.clock_reads);
            placed.clock_literal = signal.storage == Storage::Register && !signal.clock.inverted &&
                                   terms(signal.clock).size() == 1 && placed.clock_reads.size() == 1;
        }
        for (std::size_t n = 0; n < signals_.size(); ++n)
            if (is_read[n] && signals_[n].declared_node && !signals_[n].data.present())
                throw LogicError(signals_[n].name + " is read, but it is a node without logic");
        return result;
    }

    // The block test of the placer: whether the clusters, the control terms
    // and the clock lines of a block can serve these functions in these
    // macrocells, by the rules that allocate() chooses the records with.
    Mach5BlockLimit block_limit(const Mach5BlockContent& content, const std::array<int, 4>& clock_signals) const
    {
        std::vector<const Signal*> logic;
        Mach5ClusterDemand demand;
        for (unsigned cell = 0; cell < cells; ++cell) {
            if (content.cells[cell] < 0)
                continue;
            const auto& user = signals_[std::size_t(content.cells[cell])];
            logic.push_back(&user);
            demand.terms[cell]     = unsigned(terms(user.data).size());
            demand.exclusive[cell] = user.exclusive.present();
        }
        unsigned short_cell = 0;
        if (!mach5_allocate_clusters(demand, short_cell))
            return Mach5BlockLimit::Clusters;
        std::map<std::string, int> numbers;
        const auto identity = [&](const Function& function) {
            std::string key = function.inverted ? "-" : "+";
            for (const auto& row : terms(function))
                key += row + "|";
            return numbers.emplace(key, int(numbers.size())).first->second;
        };
        std::set<int> enables;
        std::vector<Mach5SetResetTerm> wanted;
        std::vector<int> wanted_number;
        bool idle = false;
        for (const auto* user : logic) {
            if (user->output_enable.present())
                enables.insert(identity(user->output_enable));
            const Function* function = nullptr;
            if (user->storage == Storage::Latch && user->clock.present())
                function = &user->clock;
            else if (user->storage == Storage::Register)
                function = set_reset(*user);
            if (!function) {
                idle = idle || user->storage == Storage::Register;
                continue;
            }
            const int number = identity(*function);
            auto found       = std::find(wanted_number.begin(), wanted_number.end(), number);
            if (found == wanted_number.end()) {
                found = wanted_number.insert(wanted_number.end(), number);
                wanted.emplace_back();
            }
            auto& term        = wanted[std::size_t(found - wanted_number.begin())];
            term.latch_enable = term.latch_enable || user->storage == Storage::Latch;
            term.complemented = function->inverted;
        }
        if (enables.size() > 2 || !mach5_allocate_set_reset(wanted, idle))
            return Mach5BlockLimit::ControlTerms;
        std::vector<Mach5ClockClass> classes;
        std::vector<std::string> class_keys;
        std::vector<Mach5ClockUser> order;
        bool latches = false;
        for (const auto* user : logic) {
            if (user->storage == Storage::Latch) {
                order.emplace_back();
                latches = true;
                continue;
            }
            if (user->storage != Storage::Register || !user->clock.present())
                continue;
            Mach5ClockClass taken;
            std::string key;
            if (const auto& clock = terms(user->clock); !user->clock.inverted && clock.size() == 1) {
                std::size_t literals = 0, column = 0;
                for (std::size_t i = 0; i < clock.front().size(); ++i)
                    if (clock.front()[i] != '-') {
                        ++literals;
                        column = i;
                    }
                const auto pin = literals == 1 ? std::find(clock_signals.begin(), clock_signals.end(),
                                                           index_.at(pla_.inputs[column]))
                                               : clock_signals.end();
                if (pin != clock_signals.end()) {
                    taken.pin       = true;
                    taken.rising    = clock.front()[column] == '1';
                    taken.clock_pin = int(pin - clock_signals.begin());
                    taken.enable    = user->enable.present() ? identity(user->enable) : -1;
                    key = "pin " + std::to_string(taken.clock_pin) + (taken.rising ? " rising " : " falling ") +
                          std::to_string(taken.enable);
                }
            }
            if (!taken.pin) {
                // Only the clock of a clock pin has an enable.
                if (user->enable.present())
                    return Mach5BlockLimit::ClockLines;
                taken.rising = !user->clock.inverted;
                key          = "term " + std::to_string(identity(user->clock));
            }
            auto found = std::find(class_keys.begin(), class_keys.end(), key);
            if (found == class_keys.end()) {
                found = class_keys.insert(class_keys.end(), key);
                classes.push_back(taken);
            }
            order.push_back({int(found - class_keys.begin())});
        }
        if (!mach5_allocate_clock_lines(classes, order, latches && layout_.segments < 5))
            return Mach5BlockLimit::ClockLines;
        return Mach5BlockLimit::None;
    }

    // The Pin and Node records of the places that a placement of the placer
    // gives the signals without a stated place.
    std::vector<Record> place_records(const Mach5Placement& placement) const
    {
        std::vector<Record> chosen;
        for (std::size_t n = 0; n < signals_.size(); ++n) {
            const auto& signal = signals_[n];
            if (signal.pin || signal.node)
                continue;
            if (!signal.declared_node && placement.pins[n])
                chosen.push_back(own_record("Pin", {layout_.pin_name(placement.pins[n]), signal.name}));
            else if (signal.declared_node && placement.cells[n] >= 0)
                chosen.push_back(own_record("Node", {std::to_string(placement.cells[n] + 2), signal.name}));
        }
        return chosen;
    }

    void notes(FuseImage& image) const
    {
        image.pin_signals.assign(layout_.pins + 1, {});
        image.node_signals.assign(layout_.macrocells, {});
        for (const auto& signal : signals_) {
            if (signal.pin)
                image.pin_signals[signal.pin] = signal.name;
            if (signal.node && signal.macrocell_of < 0)
                image.node_signals[std::size_t(signal.cell)] = signal.name;
        }
    }

    // The simulation model of the fit: the logic of every macrocell, and
    // which of its two source elements the logic that reads it takes.
    void simulation(FuseImage& image) const
    {
        constexpr unsigned elements = Mach5DeviceLayout::elements_per_block;
        const auto function         = [&](const Function& f) {
            return Mach5SimulationSignal::Function{f.present(), f.inverted, terms(f)};
        };
        const auto taken = [&](std::size_t element) { return element_used_[element] || element_read_[element]; };
        std::vector<Mach5SimulationSignal> list;
        for (const auto& signal : signals_) {
            if (!signal.data.present() || signal.cell < 0)
                continue;
            const auto cell = std::size_t(signal.cell) / cells * elements + std::size_t(signal.cell) % cells;
            list.push_back({signal.name, signal.storage != Storage::Combinatorial, function(signal.data),
                            function(signal.exclusive), function(signal.clock), function(signal.enable),
                            function(signal.reset), function(signal.preset), function(signal.output_enable),
                            taken(cell), taken(cell + cells)});
        }
        // The simulation names a macrocell by its signal.
        auto inputs = pla_.inputs;
        for (auto& input : inputs) {
            const auto& source = signals_[std::size_t(index_.at(input))];
            if (source.macrocell_of >= 0)
                input = signals_[std::size_t(source.macrocell_of)].name;
        }
        build_mach5_simulation_model(image, design_, inputs, list);
    }

   private:
    // ---- the design ------------------------------------------------------
    void read_design()
    {
        for (const auto& pin : design_.pins) {
            if (pin.inverted || (!pin.pair.empty() && !pin.names_macrocell))
                throw LogicError(pin.name + ": MACH 5 designs declare no pin polarity and no input pairing");
            Signal signal;
            signal.name          = pin.name;
            signal.declared_node = pin.node;
            index_.emplace(pin.name, int(signals_.size()));
            signals_.push_back(std::move(signal));
        }
        for (const auto& pin : design_.pins)
            if (pin.names_macrocell) {
                auto& signal        = signals_[std::size_t(index_.at(pin.name))];
                signal.macrocell_of = index_.at(pin.pair);
                signal.node         = true;
            }
        for (std::size_t column = 0; column < pla_.outputs.size(); ++column) {
            auto label = pla_.outputs[column];
            Function function;
            function.column = int(column);
            function.label  = label;
            while (!label.empty() && (label.back() == '-' || label.back() == '%')) {
                function.inverted = !function.inverted;
                label.pop_back();
            }
            const auto dot   = label.rfind('.');
            const auto name  = label.substr(0, dot);
            auto kind        = dot == std::string::npos ? std::string{} : label.substr(dot + 1);
            const auto found = index_.find(name);
            if (found == index_.end())
                throw LogicError("output " + name + " is not a declared pin or node");
            auto& signal         = signals_[std::size_t(found->second)];
            const bool exclusive = kind.compare(0, 3, "XOR") == 0;
            const bool left      = kind.compare(0, 4, "XORL") == 0;
            if (exclusive)
                kind = kind.size() > 4 ? kind.substr(5) : std::string{};
            if (kind.empty() || kind == "REG" || kind == "G") {
                const auto storage = kind.empty()    ? Storage::Combinatorial
                                     : kind == "REG" ? Storage::Register
                                                     : Storage::Latch;
                auto& slot         = left ? signal.exclusive : signal.data;
                if (slot.present() || (signal.storage != Storage::None && signal.storage != storage))
                    throw LogicError("output written twice: " + function.label);
                signal.storage = storage;
                slot           = std::move(function);
            } else if (kind == "T") {
                throw LogicError("a T flip-flop with an XOR term does not fit a MACH 5 macrocell: " + function.label);
            } else {
                auto* slot = kind == "C"    ? &signal.clock
                             : kind == "CE" ? &signal.enable
                             : kind == "RE" ? &signal.reset
                             : kind == "PR" ? &signal.preset
                             : kind == "OE" ? &signal.output_enable
                                            : nullptr;
                if (!slot)
                    throw LogicError("Extension ." + kind + " is not supported for '.ob'");
                *slot = std::move(function);
            }
        }
        for (auto& signal : signals_) {
            const auto controls = {&signal.clock, &signal.enable, &signal.reset, &signal.preset, &signal.output_enable};
            if (signal.exclusive.present() && !signal.data.present())
                throw LogicError(signal.exclusive.label + " has no XORR function beside it");
            if (signal.exclusive.present() && signal.exclusive.inverted != signal.data.inverted)
                throw LogicError(signal.name + ": the two XOR functions differ in polarity");
            for (const auto* function : controls) {
                if (!function->present())
                    continue;
                if (!signal.data.present())
                    throw LogicError(function->label + ": " + signal.name + " has no logic");
                if (terms(*function).size() > 1)
                    throw LogicError(function->label + " has more than one product term");
            }
            if (terms(signal.exclusive).size() > 1)
                throw LogicError(signal.exclusive.label + " has more than one product term");
            if (signal.enable.inverted || signal.output_enable.inverted)
                throw LogicError(signal.name + ": a clock enable or output enable cannot be complemented");
            if (signal.reset.present() && signal.preset.present())
                throw LogicError(signal.name + ": a MACH 5 macrocell has a set or a reset, not both");
            const bool set_reset = signal.reset.present() || signal.preset.present();
            if (signal.storage == Storage::Combinatorial &&
                (signal.clock.present() || signal.enable.present() || set_reset))
                throw LogicError(signal.name + ": clock, clock enable, set or reset without a register");
            if (signal.storage == Storage::Latch && (signal.enable.present() || set_reset))
                throw LogicError(signal.name + ": a MACH 5 latch has no clock enable, set or reset");
            if ((signal.storage == Storage::Register || signal.storage == Storage::Latch) && !signal.clock.present())
                throw LogicError(signal.name + ": the " +
                                 (signal.storage == Storage::Latch ? "latch has no enable" : "register has no clock"));
            if (signal.data.present())
                signal.placed_terms.assign(terms(signal.data).size(), false);
        }
    }

    // The set or reset function of a register. One without a product term
    // that is not complemented never sets or resets: its register is one
    // without set and reset.
    const Function* set_reset(const Signal& signal) const
    {
        const auto& function = signal.reset.present() ? signal.reset : signal.preset;
        return function.present() && (!terms(function).empty() || function.inverted) ? &function : nullptr;
    }

    const std::vector<std::string>& terms(const Function& function) const
    {
        static const std::vector<std::string> none;
        return function.present() ? pla_.terms[std::size_t(function.column)] : none;
    }

    // ---- helpers ---------------------------------------------------------
    Signal& signal(const Record& record, std::size_t field)
    {
        const auto found = index_.find(record.fields[field]);
        if (found == index_.end())
            record.fail("the design has no signal " + record.fields[field]);
        return signals_[std::size_t(found->second)];
    }
    int number_of(const Signal& signal) const { return int(&signal - signals_.data()); }

    // "0A": segment and block letter.
    unsigned block(const Record& record, std::size_t field) const
    {
        const auto text = upper(record.fields[field]);
        if (text.size() < 2 || text.find_first_not_of("0123456789") != text.size() - 1 || text.size() > 4 ||
            text.back() < 'A' || text.back() > 'D' || std::stoul(text) >= layout_.segments)
            record.fail("no block " + record.fields[field]);
        return unsigned(std::stoul(text)) * Mach5DeviceLayout::blocks_per_segment + unsigned(text.back() - 'A');
    }
    // A control term by name, or CLUSTER.TERM.
    unsigned row(const Record& record, std::size_t field) const
    {
        const auto text = upper(record.fields[field]);
        const auto name = std::find(control_names.begin(), control_names.end(), text);
        if (name != control_names.end())
            return unsigned(name - control_names.begin());
        const auto dot    = text.find('.');
        const auto digits = [](const std::string& part) {
            return !part.empty() && part.size() <= 2 && part.find_first_not_of("0123456789") == std::string::npos;
        };
        if (dot == std::string::npos || !digits(text.substr(0, dot)) || !digits(text.substr(dot + 1)) ||
            std::stoul(text.substr(0, dot)) >= cells || std::stoul(text.substr(dot + 1)) >= cluster_terms)
            record.fail("no row " + record.fields[field]);
        return control_terms + unsigned(std::stoul(text.substr(0, dot))) * cluster_terms +
               unsigned(std::stoul(text.substr(dot + 1)));
    }
    Content& content(unsigned block, unsigned row) { return rows_[std::size_t(block) * term_rows + row]; }

    template <class Table>
    int choice(unsigned choices, unsigned line, Table&& table) const
    {
        for (unsigned n = 0; n < choices; ++n)
            if (table(n) == line)
                return int(n);
        return -1;
    }

    // The term of a PLA row in a block: each literal on the array input that
    // carries its signal there.
    Term product(unsigned block, const std::string& pattern, const std::string& user) const
    {
        Term term;
        term.fill(Literal::DontCare);
        for (std::size_t column = 0; column < pattern.size(); ++column) {
            if (pattern[column] == '-')
                continue;
            if (pattern[column] != '0' && pattern[column] != '1')
                throw LogicError(user + ": the PLA row " + pattern + " is no product term");
            const auto& name = pla_.inputs[column];
            const auto input = signal_input_.find({block, index_.at(name)});
            if (input == signal_input_.end())
                throw LogicError(user + " reads " + name + ", which no array input of block " + block_name(block) +
                                 " carries");
            term[input->second] = pattern[column] == '1' ? Literal::Positive : Literal::Negative;
        }
        return term;
    }
    // What a function with at most one product term asks of its row.
    Content function_content(unsigned block, const Function& function) const
    {
        Content result;
        result.user = function.label;
        if (terms(function).empty()) {
            result.kind = Content::Zero;
            return result;
        }
        result.term = product(block, terms(function).front(), function.label);
        result.kind = blank(result.term) ? Content::Blank : Content::Product;
        return result;
    }
    void claim(unsigned block, unsigned row, const Content& wanted)
    {
        auto& held = content(block, row);
        if (held.kind == Content::Free) {
            held = wanted;
        } else if (!same(held, wanted)) {
            throw LogicError("row " + row_name(row) + " of block " + block_name(block) + " cannot serve " + held.user +
                             " and " + wanted.user + ": they need different terms");
        }
    }
    void claim(unsigned block, unsigned row, Content::Kind kind, const std::string& user)
    {
        Content wanted;
        wanted.kind = kind;
        wanted.user = user;
        claim(block, row, wanted);
    }

    // ---- places ----------------------------------------------------------
    void apply(const Record& record)
    {
        const auto& kind = record.kind;
        if (kind == "PIN")
            place_pin(record, record.fields[0], signal(record, 1));
        else if (kind == "NODE")
            place_node(record, record.number(0, layout_.macrocells + 2, "node"), signal(record, 1));
        else if (kind == "FEED")
            feed(record);
        else if (kind == "DRIVE")
            drive(record);
        else if (kind == "LISTEN")
            listen(record);
        else if (kind == "INPUT")
            input(record);
        else if (kind == "CLUSTER")
            cluster(record);
        else if (kind == "TERM")
            term(record);
        else if (kind == "PINCLOCK")
            pin_clock(record);
        else if (kind == "CLOCK")
            clock(record);
        else if (kind == "CONTROL")
            control(record);
        else if (kind == "POWER")
            power(record);
        else if (kind == "SLEW")
            slew(record);
    }

    void place_pin(const Record& record, const std::string& name, Signal& signal)
    {
        const unsigned number = layout_.pin_number(upper(name));
        if (!number)
            record.fail(layout_.device + " has no pin " + name);
        if (signal.declared_node)
            record.fail("placement pin/node type differs for " + signal.name);
        if (signal.pin || signal.node)
            record.fail(signal.name + " has a place already");
        const auto pin = layout_.pin(number);
        if (pin.kind == Mach5PinKind::Io) {
            const auto pad = std::size_t(pin.block) * cells + pin.pad;
            if (pad_owner_[pad] >= 0)
                record.fail("pin " + name + " carries " + signals_[std::size_t(pad_owner_[pad])].name + " already");
            pad_owner_[pad] = number_of(signal);
            signal.pad      = int(pad);
        } else if (pin.kind == Mach5PinKind::Clock) {
            if (clock_owner_[pin.clock] >= 0)
                record.fail("pin " + name + " carries " + signals_[std::size_t(clock_owner_[pin.clock])].name +
                            " already");
            clock_owner_[pin.clock] = number_of(signal);
            signal.clock_pin        = int(pin.clock);
        } else {
            record.fail("pin " + name + " is no I/O or clock pin");
        }
        signal.pin = number;
    }

    // Macrocell nodes are numbered from 2, as on the other families.
    void place_node(const Record& record, unsigned number, Signal& signal)
    {
        if (number < 2)
            record.fail("no node " + std::to_string(number));
        if (!signal.declared_node)
            record.fail("placement pin/node type differs for " + signal.name);
        if (signal.pin || signal.node)
            record.fail(signal.name + " has a place already");
        if (!signal.data.present())
            record.fail("node " + signal.name + " has no logic");
        signal.node = true;
        signal.cell = int(number - 2);
    }

    // The macrocell of every signal with logic: a node's own, a pin's the
    // one of its pad.
    void place_logic()
    {
        place_locations();
        for (auto& signal : signals_) {
            if (!signal.data.present())
                continue;
            if (!signal.node) {
                if (signal.clock_pin >= 0)
                    throw LogicError(signal.name + " has logic and cannot be on a clock pin");
                if (signal.pad < 0)
                    throw LogicError(signal.name + " has no place: the placement names no pin or node for it");
                signal.cell = signal.pad;
            }
            auto& owner = cell_owner_[std::size_t(signal.cell)];
            if (owner >= 0)
                throw LogicError(signals_[std::size_t(owner)].name + " and " + signal.name +
                                 " are placed on one macrocell");
            owner = number_of(signal);
        }
        for (auto& signal : signals_)
            if (signal.macrocell_of >= 0)
                signal.cell = signals_[std::size_t(signal.macrocell_of)].cell;
        // Every signal that logic reads needs a place to be read from.
        std::set<std::size_t> read;
        for (const auto& rows : pla_.terms)
            for (const auto& pattern : rows)
                for (std::size_t column = 0; column < pattern.size(); ++column)
                    if (pattern[column] != '-')
                        read.insert(column);
        for (const auto column : read) {
            const auto& signal = signals_[std::size_t(index_.at(pla_.inputs[column]))];
            if (!signal.pin && signal.cell < 0)
                throw LogicError(signal.name + " has no place: the placement names no pin or node for it");
        }
    }

    // The locations that the PLA gives its signals.
    void place_locations()
    {
        for (const auto& pin : design_.pins) {
            // A location in the PLA is a placement record of its own.
            auto& signal = signals_[std::size_t(index_.at(pin.name))];
            if (!pin.number || signal.pin || signal.node)
                continue;
            // The PLA numbers the pins; an array package names them by ball.
            Record record;
            record.kind   = pin.node ? "NODE" : "PIN";
            record.fields = {std::to_string(pin.number), pin.name};
            if (pin.node)
                place_node(record, record.number(0, layout_.macrocells + 2, "node"), signal);
            else if (pin.number > layout_.pins)
                record.fail(layout_.device + " has no pin " + record.fields[0]);
            else
                place_pin(record, layout_.pin_name(pin.number), signal);
        }
    }

    // ---- routes ----------------------------------------------------------
    // A block-interconnect line of a segment, as the records name it.
    std::pair<unsigned, unsigned> segment_line(const Record& record, std::size_t field) const
    {
        const unsigned segment = record.number(field, layout_.segments, "segment");
        return {segment, record.number(field + 1, 128, "block-interconnect line")};
    }
    struct Line
    {
        int signal      = -1;
        int from        = -1;  // the segment-interconnect line it listens to, -1 for a source of the segment
        int source      = -1;  // of a line with a source of the segment: 0 macrocell, 1 pad, 2 clock pin
        unsigned record = 0;
    };
    struct LongLine
    {
        int signal       = -1;
        unsigned segment = 0, line = 0;
        unsigned record = 0;
    };
    void occupy(const Record& record, std::pair<unsigned, unsigned> where, const Signal& signal, int from,
                int source = -1)
    {
        auto& line = lines_[where];
        if (line.signal >= 0)
            record.fail("line " + std::to_string(where.second) + " of segment " + std::to_string(where.first) +
                        " carries " + signals_[std::size_t(line.signal)].name + " already");
        line.signal = number_of(signal);
        line.from   = from;
        line.source = source;
        line.record = record.line;
    }

    // Feed SEGMENT LINE SIGNAL Cell|Pad|Clock: a source element of the
    // segment drives a block-interconnect line.
    void feed(const Record& record)
    {
        const auto where = segment_line(record, 0);
        auto& source     = signal(record, 2);
        const auto kind  = record.word(3, {"CELL", "PAD", "CLOCK"});
        if (kind == 2) {
            if (source.clock_pin < 0)
                record.fail(source.name + " is on no clock pin");
            const auto clock = unsigned(source.clock_pin);
            if (layout_.clock_segments[clock] != where.first)
                record.fail("the clock pin of " + source.name + " enters segment " +
                            std::to_string(layout_.clock_segments[clock]));
            const int select = choice(Mach5DeviceLayout::clock_choices, where.second,
                                      [&](unsigned n) { return layout_.clock_line(clock, n); });
            if (select < 0)
                record.fail("the clock pin of " + source.name + " cannot drive line " + record.fields[1]);
            if (physical_.clock_selects[clock] != Mach5DeviceLayout::unconnected)
                record.fail("the clock pin of " + source.name + " drives a line already");
            physical_.clock_selects[clock] = std::uint8_t(select);
        } else {
            const auto element = source_element(record, source, kind == 1);
            const auto block   = element / Mach5DeviceLayout::elements_per_block;
            const auto index   = element % Mach5DeviceLayout::elements_per_block;
            if (block / Mach5DeviceLayout::blocks_per_segment != where.first)
                record.fail(source.name + " is in segment " +
                            std::to_string(block / Mach5DeviceLayout::blocks_per_segment));
            const int select = choice(Mach5DeviceLayout::level2_choices, where.second,
                                      [&](unsigned n) { return layout_.level2_line(block, index, n); });
            if (select < 0)
                record.fail("the " + std::string(kind ? "pad" : "macrocell") + " of " + source.name +
                            " cannot drive line " + record.fields[1]);
            if (element_used_[element])
                record.fail("the " + std::string(kind ? "pad" : "macrocell") + " of " + source.name +
                            " drives a line already");
            element_used_[element]                        = true;
            physical_.blocks[block].level2_selects[index] = std::uint8_t(select);
        }
        occupy(record, where, source, -1, int(kind));
    }

    // The source element of a signal, [32 * block + element]: its macrocell
    // feedback or its pad.
    unsigned source_element(const Record& record, Signal& source, bool pad)
    {
        if (!pad) {
            if (source.cell < 0)
                record.fail(source.name + " has no macrocell");
            return unsigned(source.cell) / cells * Mach5DeviceLayout::elements_per_block +
                   unsigned(source.cell) % cells;
        }
        int place = source.pad;
        if (place < 0) {
            // A node without a pin of its own is read through the pad of its
            // macrocell, which must be free for it.
            if (source.cell < 0)
                record.fail(source.name + " has no pad");
            if (pad_owner_[std::size_t(source.cell)] >= 0)
                record.fail("the pad of " + source.name + " carries " +
                            signals_[std::size_t(pad_owner_[std::size_t(source.cell)])].name);
            source.pad_read = true;
            place           = source.cell;
        }
        return unsigned(place) / cells * Mach5DeviceLayout::elements_per_block + cells + unsigned(place) % cells;
    }

    // Drive LONG SIGNAL SEGMENT LINE: a block-interconnect line of a
    // segment drives a segment-interconnect line.
    void drive(const Record& record)
    {
        const unsigned g   = record.number(0, layout_.lines, "segment-interconnect line");
        const auto& source = signal(record, 1);
        const auto where   = segment_line(record, 2);
        auto& line         = long_lines_[g];
        if (line.signal >= 0)
            record.fail("segment-interconnect line " + record.fields[0] + " carries " +
                        signals_[std::size_t(line.signal)].name + " already");
        connect(record, g, where, false);
        line = {number_of(source), where.first, where.second, record.line};
    }

    // Listen SEGMENT LINE SIGNAL LONG: a block-interconnect line of a
    // segment takes a segment-interconnect line.
    void listen(const Record& record)
    {
        const auto where   = segment_line(record, 0);
        const auto& source = signal(record, 2);
        const unsigned g   = record.number(3, layout_.lines, "segment-interconnect line");
        connect(record, g, where, true);
        occupy(record, where, source, int(g));
    }

    void connect(const Record& record, unsigned g, std::pair<unsigned, unsigned> where, bool listens)
    {
        const int select = choice(Mach5DeviceLayout::level3_choices, where.second,
                                  [&](unsigned n) { return layout_.level3_line(where.first, g, n); });
        if (select < 0)
            record.fail("segment-interconnect line " + std::to_string(g) + " does not reach line " +
                        std::to_string(where.second) + " of segment " + std::to_string(where.first));
        const auto index = std::size_t(layout_.lines) * where.first + g;
        if (physical_.level3_selects[index] != Mach5DeviceLayout::unconnected)
            record.fail("segment-interconnect line " + std::to_string(g) + " is connected in segment " +
                        std::to_string(where.first) + " already");
        physical_.level3_selects[index] = std::uint8_t(select);
        physical_.level3_listens[index] = listens;
    }

    // Every line must carry the signal of its record from a source element.
    void check_routes()
    {
        for (const auto& [g, line] : long_lines_) {
            const auto origin = lines_.find({line.segment, line.line});
            if (origin == lines_.end() || origin->second.signal != line.signal)
                throw LogicError("placement line " + std::to_string(line.record) + ": line " +
                                 std::to_string(line.line) + " of segment " + std::to_string(line.segment) +
                                 " does not carry " + signals_[std::size_t(line.signal)].name);
        }
        for (const auto& [where, line] : lines_) {
            std::set<std::pair<unsigned, unsigned>> seen{where};
            auto at = line;
            while (at.from >= 0) {
                const auto source = long_lines_.find(unsigned(at.from));
                if (source == long_lines_.end() || source->second.signal != line.signal)
                    throw LogicError("placement line " + std::to_string(at.record) + ": segment-interconnect line " +
                                     std::to_string(at.from) + " does not carry " +
                                     signals_[std::size_t(line.signal)].name);
                const std::pair<unsigned, unsigned> next{source->second.segment, source->second.line};
                if (!seen.insert(next).second)
                    throw LogicError("placement line " + std::to_string(at.record) + ": " +
                                     signals_[std::size_t(line.signal)].name + " is routed in a loop without a source");
                at = lines_.at(next);
            }
        }
    }

    // Input BLOCK INPUT SIGNAL LINE|Local: an array input reads a signal
    // from a block-interconnect line of its segment or from its local
    // source, the macrocell or pad of its own number.
    void input(const Record& record)
    {
        const unsigned b     = block(record, 0);
        const unsigned index = record.number(1, array_inputs, "array input");
        auto& source         = signal(record, 2);
        auto& held           = input_signal_[std::size_t(b) * array_inputs + index];
        if (held >= 0)
            record.fail("array input " + record.fields[1] + " of block " + block_name(b) + " reads " +
                        signals_[std::size_t(held)].name + " already");
        if (upper(record.fields[3]) == "LOCAL") {
            const auto place = int(b * cells + index % cells);
            if (index < cells) {
                if (source.cell != place)
                    record.fail("the local source of that array input is not the macrocell of " + source.name);
            } else if (pad_owner_[std::size_t(place)] >= 0 ? source.pad != place : source.cell != place || source.pin) {
                record.fail("the local source of that array input is not the pad of " + source.name);
            } else if (source.pad != place) {
                source.pad_read = true;
            }
            element_read_[std::size_t(b) * Mach5DeviceLayout::elements_per_block + index] = true;
        } else {
            const unsigned line = record.number(3, 128, "block-interconnect line");
            const int select    = choice(Mach5DeviceLayout::level1_choices, line,
                                         [&](unsigned n) { return layout_.level1_line(b, index, n); });
            if (select < 0)
                record.fail("array input " + record.fields[1] + " of block " + block_name(b) + " cannot read line " +
                            record.fields[3]);
            const auto carried = lines_.find({b / Mach5DeviceLayout::blocks_per_segment, line});
            if (carried == lines_.end() || carried->second.signal != number_of(source))
                record.fail("line " + record.fields[3] + " of segment " +
                            std::to_string(b / Mach5DeviceLayout::blocks_per_segment) + " does not carry " +
                            source.name);
            physical_.blocks[b].level1_selects[index] = std::uint8_t(select);
        }
        held = number_of(source);
        if (!signal_input_.emplace(std::make_pair(b, number_of(source)), index).second)
            record.fail("block " + block_name(b) + " reads " + source.name + " through another array input already");
    }

    // ---- records that the placement leaves open ---------------------------
    // A record that the fitter chose itself, as a placement states it.
    static Record own_record(const std::string& kind, std::vector<std::string> fields)
    {
        Record record;
        record.kind   = upper(kind);
        record.chosen = kind;
        for (const auto& field : fields)
            record.chosen += " " + field;
        record.fields = std::move(fields);
        return record;
    }

    // A placement can leave three groups of records to the fitter: Cluster
    // and Term, Control, PinClock and Clock. A group without any record is
    // chosen here, block by block, from the macrocells that the placement
    // gives the signals and from the records of the other groups, which
    // are in place by now. The choices come back as records and pass the
    // same checks as records of a placement file. `routes` tells that the
    // placement states the routes.
    std::vector<Record> allocate(const std::vector<Record>& records, bool routes)
    {
        const auto given = [&](const char* kind) {
            return std::any_of(records.begin(), records.end(),
                               [&](const Record& record) { return record.kind == kind; });
        };
        const bool rows     = !given("CLUSTER") && !given("TERM");
        const bool controls = !given("CONTROL");
        const bool clocks   = !given("PINCLOCK") && !given("CLOCK");
        std::vector<Record> chosen;
        const auto choose = [&](const char* kind, std::vector<std::string> fields) {
            chosen.push_back(own_record(kind, std::move(fields)));
        };
        for (unsigned b = 0; b < layout_.blocks(); ++b) {
            std::vector<const Signal*> logic;  // in the order of the macrocells
            for (unsigned cell = 0; cell < cells; ++cell) {
                const int owner = cell_owner_[std::size_t(b) * cells + cell];
                if (owner >= 0 && signals_[std::size_t(owner)].data.present())
                    logic.push_back(&signals_[std::size_t(owner)]);
            }
            const auto name = block_name(b);
            if (rows && !logic.empty())
                allocate_rows(b, logic, choose);
            if ((!controls && !clocks) || logic.empty())
                continue;
            // A number for each different function: its rows and polarity.
            std::map<std::string, int> numbers;
            const auto identity = [&](const Function& function) {
                std::string key = function.inverted ? "-" : "+";
                for (const auto& row : terms(function))
                    key += row + "|";
                return numbers.emplace(key, int(numbers.size())).first->second;
            };
            if (controls) {
                // The output enables take OE0 and OE1 in the order of the
                // macrocells.
                std::vector<int> enables;
                for (const auto* user : logic) {
                    if (!user->output_enable.present())
                        continue;
                    const int number = identity(user->output_enable);
                    auto found       = std::find(enables.begin(), enables.end(), number);
                    if (found == enables.end()) {
                        if (enables.size() == 2)
                            throw LogicError("block " + name + " has too few output enables: " +
                                             user->output_enable.label + " is the third different one");
                        found = enables.insert(enables.end(), number);
                    }
                    choose("Control", {name, "OE" + std::to_string(found - enables.begin()), user->name + ".OE"});
                }
                // Sets, resets and the latch enable take RI0 to RI2.
                std::vector<Mach5SetResetTerm> wanted;
                std::vector<int> wanted_number;
                std::vector<std::pair<const Signal*, std::size_t>> users;
                bool idle = false;
                for (const auto* user : logic) {
                    const Function* function = nullptr;
                    if (user->storage == Storage::Latch && user->clock.present())
                        function = &user->clock;
                    else if (user->storage == Storage::Register)
                        function = set_reset(*user);
                    if (!function) {
                        idle = idle || user->storage == Storage::Register;
                        continue;
                    }
                    const int number = identity(*function);
                    auto found       = std::find(wanted_number.begin(), wanted_number.end(), number);
                    if (found == wanted_number.end()) {
                        found = wanted_number.insert(wanted_number.end(), number);
                        wanted.emplace_back();
                    }
                    auto& term        = wanted[std::size_t(found - wanted_number.begin())];
                    term.latch_enable = term.latch_enable || user->storage == Storage::Latch;
                    term.complemented = function->inverted;
                    users.emplace_back(user, std::size_t(found - wanted_number.begin()));
                }
                const auto lines = mach5_allocate_set_reset(wanted, idle);
                if (!lines)
                    throw LogicError("block " + name + " has too few set/reset terms: RI0 to RI2 cannot hold the " +
                                     std::to_string(wanted.size() + (idle ? 1 : 0)) +
                                     " different sets, resets and latch enables of its macrocells");
                for (const auto& [user, n] : users)
                    choose("Control", {name, "RI" + std::to_string((*lines)[n]),
                                       user->name + (user->storage == Storage::Latch ? ".C"
                                                     : user->preset.present()        ? ".PR"
                                                                                     : ".RE")});
            }
            // The clock lines. A register is on a clock pin if the placement
            // says so; where it says nothing, if its clock is the signal of
            // a clock pin or the complement of one.
            std::vector<Mach5ClockClass> classes;
            std::vector<int> class_signal;
            std::vector<std::string> class_keys;
            std::vector<Mach5ClockUser> order;
            std::vector<std::pair<const Signal*, std::size_t>> registers;
            bool latches = false;
            for (const auto* user : logic) {
                if (user->storage == Storage::Latch) {
                    order.emplace_back();
                    latches = true;
                    continue;
                }
                if (user->storage != Storage::Register || !user->clock.present())
                    continue;
                int source  = -1;
                bool rising = true;
                if (const auto& clock = terms(user->clock); !user->clock.inverted && clock.size() == 1) {
                    std::size_t literals = 0, column = 0;
                    for (std::size_t i = 0; i < clock.front().size(); ++i)
                        if (clock.front()[i] != '-') {
                            ++literals;
                            column = i;
                        }
                    const auto found = literals == 1 ? index_.find(pla_.inputs[column]) : index_.end();
                    if (found != index_.end() && signals_[std::size_t(found->second)].clock_pin >= 0) {
                        source = found->second;
                        rising = clock.front()[column] == '1';
                    }
                }
                Mach5ClockClass taken;
                // A clock that the stated routes do not bring to the block
                // is no product term either.
                if (!clocks && user->clock_line < 0 && source >= 0 && routes && !signal_input_.count({b, source}))
                    continue;  // the checks of the records name what is missing
                if (!clocks)
                    taken.pin = user->clock_line >= 0;
                else if (!controls && user->clock_term < 0 && source < 0)
                    continue;  // the checks of the records name what is missing
                else
                    taken.pin = user->clock_term < 0 && source >= 0;
                std::string key;
                if (taken.pin) {
                    taken.rising    = rising;
                    taken.clock_pin = source < 0 ? -1 : signals_[std::size_t(source)].clock_pin;
                    taken.enable    = user->enable.present() ? identity(user->enable) : -1;
                    if (!clocks)
                        taken.fixed = user->clock_line;
                    else if (user->enable_term >= 0)
                        taken.fixed = user->enable_term == 0 ? 0 : user->enable_term < 3 ? 1 : rising ? 2 : 3;
                    key = "pin " + std::to_string(taken.clock_pin) + (rising ? " rising " : " falling ") +
                          std::to_string(taken.enable);
                } else {
                    taken.rising = !user->clock.inverted;
                    taken.fixed  = user->clock_term;
                    key          = "term " + std::to_string(identity(user->clock));
                }
                key += " " + std::to_string(taken.fixed);
                auto found = std::find(class_keys.begin(), class_keys.end(), key);
                if (found == class_keys.end()) {
                    found = class_keys.insert(class_keys.end(), key);
                    classes.push_back(taken);
                    class_signal.push_back(source);
                }
                const auto n = std::size_t(found - class_keys.begin());
                order.push_back({int(n)});
                registers.emplace_back(user, n);
            }
            const bool rest  = latches && layout_.segments < 5;
            const auto lines = mach5_allocate_clock_lines(classes, order, rest);
            if (!lines)
                throw LogicError("block " + name + " has too few clock lines: its registers have " +
                                 std::to_string(classes.size()) + " different clocks" +
                                 (rest ? ", and its latches need a line to rest on" : ""));
            std::array<bool, 3> selected{};
            for (const auto& [user, n] : registers) {
                const auto& taken   = classes[n];
                const unsigned line = (*lines)[n];
                if (!taken.pin) {
                    if (controls)
                        choose("Control", {name, "CK" + std::to_string(line), user->name + ".C"});
                    continue;
                }
                if (clocks) {
                    const unsigned selector = std::min(line, 2u);
                    if (!selected[selector])
                        choose("PinClock",
                               {name, std::to_string(selector), signals_[std::size_t(class_signal[n])].name});
                    selected[selector] = true;
                    choose("Clock", {name, std::to_string(line), user->name});
                }
                if (controls && user->enable.present())
                    choose("Control", {name,
                                       "CK" + std::to_string(line == 0   ? 0
                                                             : line == 1 ? (taken.rising ? 1 : 2)
                                                                         : 3),
                                       user->name + ".CE"});
            }
        }
        // The chosen records of each group, for the complete placement.
        const auto note = [&](const char* title, std::initializer_list<const char*> kinds) {
            bool titled = false;
            for (const auto& record : chosen) {
                if (std::find(kinds.begin(), kinds.end(), record.kind) == kinds.end())
                    continue;
                if (!titled)
                    chosen_ += std::string("; ") + title + " chosen by the fitter\n";
                titled = true;
                chosen_ += record.chosen + "\n";
            }
        };
        note("Clusters", {"CLUSTER", "TERM"});
        note("Control terms", {"CONTROL"});
        note("Clock lines", {"PINCLOCK", "CLOCK"});
        return chosen;
    }

    // The clusters of the product terms of a block and their rows: the
    // terms of a macrocell in the order of the PLA into its clusters in
    // ascending order. Term 0 of a cluster whose own macrocell has an XOR
    // term is that term.
    template <typename Choose>
    void allocate_rows(unsigned b, const std::vector<const Signal*>& logic, const Choose& choose)
    {
        const auto name = block_name(b);
        Mach5ClusterDemand demand;
        for (const auto* user : logic) {
            demand.terms[unsigned(user->cell) % cells]     = unsigned(terms(user->data).size());
            demand.exclusive[unsigned(user->cell) % cells] = user->exclusive.present();
        }
        unsigned short_cell = 0;
        const auto choice   = mach5_allocate_clusters(demand, short_cell);
        if (!choice) {
            const auto& user = signals_[std::size_t(cell_owner_[std::size_t(b) * cells + short_cell])];
            throw LogicError("block " + name + " has too few clusters within reach of its macrocells: " + user.name +
                             " alone has " + std::to_string(terms(user.data).size()) + " product terms");
        }
        for (const auto* user : logic) {
            std::size_t number = 0;
            for (unsigned c = 0; c < cells; ++c) {
                // A cluster that the terms do not reach stays free.
                if (choice->owner[c] != int(unsigned(user->cell) % cells) || number == terms(user->data).size())
                    continue;
                choose("Cluster", {name, std::to_string(c), user->name});
                for (unsigned r = demand.exclusive[c] ? 1 : 0; r < 4 && number < terms(user->data).size(); ++r)
                    choose("Term",
                           {name, std::to_string(c) + "." + std::to_string(r), user->name, std::to_string(number++)});
            }
        }
    }

    // ---- routes that the placement leaves open ----------------------------
    // The source elements that array inputs can read a signal from. An
    // input signal is read from its pin: a pad or a clock pin. A signal
    // with logic is read from its macrocell. Its pad is a second source
    // where it carries the same signal: the pin of an output, or a pad that
    // the package does not bond out and that holds no pin signal. A signal
    // with an output enable is read from its pad only, because the logic
    // means the pin.
    Mach5RouteSignal route_signal(const Signal& signal) const
    {
        using Kind = Mach5RouteSource::Kind;
        Mach5RouteSignal net;
        net.name = signal.name;
        if (signal.macrocell_of >= 0) {
            net.sources.push_back({Kind::Cell, unsigned(signal.cell) / cells, unsigned(signal.cell) % cells, false});
        } else if (signal.clock_pin >= 0) {
            net.sources.push_back({Kind::Clock, 0, unsigned(signal.clock_pin), false});
        } else if (!signal.data.present()) {
            net.sources.push_back({Kind::Pad, unsigned(signal.pad) / cells, unsigned(signal.pad) % cells, false});
        } else {
            const unsigned b = unsigned(signal.cell) / cells, k = unsigned(signal.cell) % cells;
            const bool pad = signal.pad == signal.cell || (signal.node && pad_owner_[std::size_t(signal.cell)] < 0);
            if (signal.output_enable.present() && pad) {
                net.sources.push_back({Kind::Pad, b, k, false});
            } else {
                net.sources.push_back({Kind::Cell, b, k, false});
                if (pad && !signal.output_enable.present() && (!signal.node || !layout_.pad_pin(b, k)))
                    net.sources.push_back({Kind::Pad, b, k, true});
            }
        }
        return net;
    }

    // The Feed, Drive, Listen and Input records for a placement without
    // them: every block reads the signals of its product terms through the
    // routes that route_mach5() finds. The records pass the same checks as
    // records of a placement file.
    std::vector<Record> route(const std::vector<Record>& records)
    {
        // The clock of a register is a product term only where a Control
        // record puts it; a clock pin reaches the register without an
        // array input.
        std::set<int> term_clocks;
        for (const auto& record : records) {
            if (record.kind != "CONTROL")
                continue;
            const auto dot = record.fields[2].rfind('.');
            if (dot == std::string::npos || upper(record.fields[2].substr(dot + 1)) != "C")
                continue;
            const auto found = index_.find(record.fields[2].substr(0, dot));
            if (found != index_.end())
                term_clocks.insert(found->second);
        }
        std::vector<std::set<std::string>> read(layout_.blocks());
        for (const auto& signal : signals_) {
            if (!signal.data.present())
                continue;
            for (const auto* function : {&signal.data, &signal.exclusive, &signal.clock, &signal.enable, &signal.reset,
                                         &signal.preset, &signal.output_enable}) {
                if (function == &signal.clock && signal.storage == Storage::Register &&
                    !term_clocks.count(number_of(signal)))
                    continue;
                for (const auto& pattern : terms(*function))
                    for (std::size_t column = 0; column < pattern.size(); ++column)
                        if (pattern[column] != '-')
                            read[unsigned(signal.cell) / cells].insert(pla_.inputs[column]);
            }
        }
        std::vector<Mach5RouteSignal> nets;
        std::map<int, std::size_t> net_of;
        for (unsigned b = 0; b < layout_.blocks(); ++b)
            for (const auto& name : read[b]) {
                const int number = index_.at(name);
                const auto added = net_of.emplace(number, nets.size());
                if (added.second)
                    nets.push_back(route_signal(signals_[std::size_t(number)]));
                nets[added.first->second].readers.push_back(b);
            }
        const auto routing = route_mach5(layout_, nets, route_limits_);

        std::vector<Record> chosen;
        chosen_ += "; Routes chosen by the fitter: signals " + std::to_string(routing.signals) + ", iterations " +
                   std::to_string(routing.iterations) + ", attempt " + std::to_string(routing.starts) +
                   (routing.matched ? ", array inputs by matching" : "") +
                   (routing.local_pads ? ", local reads of second-source pads" : "") + "\n";
        const auto add = [&](const std::string& kind, std::vector<std::string> fields) {
            chosen.push_back(own_record(kind, std::move(fields)));
            chosen_ += chosen.back().chosen + "\n";
        };
        static const std::array<const char*, 3> sources{"Cell", "Pad", "Clock"};
        const auto number = [](unsigned value) { return std::to_string(value); };
        for (const auto& input : routing.inputs)
            add("Input", {block_name(input.block), number(input.input), nets[input.signal].name,
                          input.line < 0 ? std::string("Local") : number(unsigned(input.line))});
        for (const auto& feed : routing.feeds)
            add("Feed", {number(feed.segment), number(feed.line), nets[feed.signal].name,
                         sources[std::size_t(nets[feed.signal].sources[feed.source].kind)]});
        for (const auto& drive : routing.drives)
            add("Drive", {number(drive.long_line), nets[drive.signal].name, number(drive.segment), number(drive.line)});
        for (const auto& listen : routing.listens)
            add("Listen",
                {number(listen.segment), number(listen.line), nets[listen.signal].name, number(listen.long_line)});
        return chosen;
    }

    // ---- logic -----------------------------------------------------------
    // The block of a signal's macrocell, which a record names as well.
    unsigned own_block(const Record& record, const Signal& signal, unsigned named) const
    {
        if (signal.cell < 0)
            record.fail(signal.name + " has no macrocell");
        if (unsigned(signal.cell) / cells != named)
            record.fail(signal.name + " is in block " + block_name(unsigned(signal.cell) / cells));
        return named;
    }

    // Cluster BLOCK CLUSTER SIGNAL: the terms of a cluster go to the
    // macrocell of a signal.
    void cluster(const Record& record)
    {
        const unsigned b = block(record, 0);
        const unsigned c = record.number(1, cells, "cluster");
        const auto& user = signal(record, 2);
        own_block(record, user, b);
        const unsigned cell = unsigned(user.cell) % cells;
        const auto reach    = mach5_steering_clusters(cell);
        if (c < reach.first || c > reach.last)
            record.fail("the macrocell of " + user.name + " cannot take cluster " + record.fields[1]);
        auto& owner = cluster_owner_[std::size_t(b) * cells + c];
        if (owner >= 0)
            record.fail("cluster " + record.fields[1] + " of block " + block_name(b) + " serves " +
                        signals_[std::size_t(owner)].name + " already");
        owner                                   = number_of(user);
        physical_.blocks[b].macrocells[c].steer = std::uint8_t(cell % 8);
    }

    // Term BLOCK CLUSTER.TERM SIGNAL NUMBER: a row of a cluster holds a
    // product term of a signal, counted from 0 in the order of the PLA.
    void term(const Record& record)
    {
        const unsigned b = block(record, 0);
        const unsigned r = row(record, 1);
        auto& user       = signal(record, 2);
        own_block(record, user, b);
        if (r < control_terms)
            record.fail("row " + record.fields[1] + " is a control term");
        const unsigned c = (r - control_terms) / cluster_terms;
        if (cluster_owner_[std::size_t(b) * cells + c] != number_of(user))
            record.fail("cluster " + std::to_string(c) + " of block " + block_name(b) + " does not serve " + user.name);
        const unsigned number = record.number(3, unsigned(user.placed_terms.size()), "product term of " + user.name);
        if (user.placed_terms[number])
            record.fail("product term " + record.fields[3] + " of " + user.name + " has a row already");
        if (content(b, r).kind != Content::Free)
            record.fail("row " + record.fields[1] + " of block " + block_name(b) + " holds a term already");
        user.placed_terms[number] = true;
        Content wanted;
        wanted.user = user.data.label;
        wanted.term = product(b, terms(user.data)[number], user.data.label);
        // A term without literals is logic 1; its row stays blank.
        wanted.kind = blank(wanted.term) ? Content::Blank : Content::Product;
        claim(b, r, wanted);
    }

    // PinClock BLOCK SELECTOR SIGNAL: the clock pin of a signal serves clock
    // line 0, clock line 1, or clock lines 2 and 3 of a block.
    void pin_clock(const Record& record)
    {
        const unsigned b        = block(record, 0);
        const unsigned selector = record.number(1, 3, "pin-clock selector");
        const auto& source      = signal(record, 2);
        if (source.clock_pin < 0)
            record.fail(source.name + " is on no clock pin");
        auto& held = pin_clock_[std::size_t(b) * 3 + selector];
        if (held >= 0)
            record.fail("that pin-clock selector takes " + signals_[std::size_t(held)].name + " already");
        held                                         = number_of(source);
        physical_.blocks[b].word.pin_clock[selector] = std::uint8_t(source.clock_pin);
    }

    // Clock BLOCK LINE SIGNAL: a register takes a clock line of its block
    // that is a clock pin.
    void clock(const Record& record)
    {
        const unsigned b = block(record, 0);
        auto& user       = signal(record, 2);
        own_block(record, user, b);
        if (user.storage != Storage::Register)
            record.fail(user.name + " is no register");
        if (user.clock_line >= 0 || user.clock_term >= 0)
            record.fail(user.name + " has a clock already");
        user.clock_line = int(record.number(1, 4, "clock line"));
    }

    // Control BLOCK TERM SIGNAL.FUNCTION: a control term of a block holds a
    // function of a signal: its output enable (OE0, OE1), its set or reset
    // (RI0 to RI2), its latch enable (RI2), its product-term clock (CK0,
    // CK3) or the enable of its pin clock (CK0 to CK3, as the clock line
    // has it).
    void control(const Record& record)
    {
        const unsigned b = block(record, 0);
        const unsigned r = row(record, 1);
        const auto dot   = record.fields[2].rfind('.');
        if (dot == std::string::npos || r >= control_terms)
            record.fail("malformed Control record");
        auto named      = record;
        named.fields[2] = record.fields[2].substr(0, dot);
        auto& user      = signal(named, 2);
        own_block(record, user, b);
        const auto kind = upper(record.fields[2].substr(dot + 1));
        const auto need = [&](const Function& function, unsigned first, unsigned last, int& slot) {
            if (!function.present())
                record.fail("the design has no function " + record.fields[2]);
            if (r < first || r > last)
                record.fail(std::string(control_names[r]) + " cannot serve " + record.fields[2]);
            if (slot >= 0)
                record.fail(record.fields[2] + " has a control term already");
            slot = int(r - first);
        };
        if (kind == "OE") {
            need(user.output_enable, row_oe0, row_oe0 + 1, user.output_term);
        } else if (kind == "RE" || kind == "PR") {
            const auto& function = kind == "RE" ? user.reset : user.preset;
            if (function.present() && !set_reset(user))
                record.fail(record.fields[2] + " has no product term: " + user.name +
                            " is a register without set and reset, whose term the fitter chooses");
            need(function, row_ri0, row_ri2, user.set_reset_line);
        } else if (kind == "CE") {
            need(user.enable, row_ck0, row_ck3, user.enable_term);
        } else if (kind == "C" && user.storage == Storage::Latch) {
            need(user.clock, row_ri2, row_ri2, user.latch_term);
        } else if (kind == "C") {
            if (user.clock_line >= 0)
                record.fail(user.name + " has a clock already");
            if (r != row_ck0 && r != row_ck3)
                record.fail(std::string(control_names[r]) + " cannot serve " + record.fields[2]);
            need(user.clock, r, r, user.clock_term);
            user.clock_term = r == row_ck0 ? 0 : 3;
        } else {
            record.fail("no control term serves " + record.fields[2]);
        }
    }

    // Power BLOCK Low|MedLow|MedHigh|High: the power level of a block with
    // logic. Without a record it is High.
    void power(const Record& record)
    {
        const unsigned b = block(record, 0);
        if (power_line_[b])
            record.fail("block " + block_name(b) + " has a power level already");
        power_line_[b]            = record.line;
        physical_.blocks[b].power = Mach5Power(record.word(1, {"LOW", "MEDLOW", "MEDHIGH", "HIGH"}));
    }

    // Slew SIGNAL Fast|Slow: the slew rate of the macrocell of a signal
    // with logic. Without a record it is fast.
    void slew(const Record& record)
    {
        const auto& user = signal(record, 0);
        if (user.cell < 0)
            record.fail(user.name + " has no macrocell");
        if (slew_set_[std::size_t(user.cell)])
            record.fail(user.name + " has a slew rate already");
        slew_set_[std::size_t(user.cell)] = true;
        physical_.blocks[unsigned(user.cell) / cells].fast_slew[unsigned(user.cell) % cells] =
            std::uint8_t(record.word(1, {"SLOW", "FAST"}));
    }

    // The clock of a line, as one of its registers asks for it.
    struct ClockUse
    {
        bool pin    = false;  // a clock pin, else a product term
        bool rising = true;   // pin: the edge; term: not complemented
        Content content;      // pin: the enable; term: the clock
        std::string user;
    };
    void agree(unsigned block, unsigned line, std::optional<ClockUse>& held, const ClockUse& wanted)
    {
        if (!held) {
            held = wanted;
        } else if (held->pin != wanted.pin || held->rising != wanted.rising || !same(held->content, wanted.content)) {
            throw LogicError("clock line " + std::to_string(line) + " of block " + block_name(block) +
                             " cannot serve " + held->user + " and " + wanted.user + ": they need different clocks");
        }
    }

    // Words and rows of every macrocell with logic, from its functions and
    // the choices of the placement.
    void build_logic()
    {
        // The set/reset terms that functions hold.
        std::vector<std::array<bool, 3>> occupied(layout_.blocks());
        for (const auto& signal : signals_) {
            if (!signal.data.present())
                continue;
            auto& rows = occupied[unsigned(signal.cell) / cells];
            if (signal.storage == Storage::Latch)
                rows[2] = true;
            else if (set_reset(signal) && signal.set_reset_line >= 0)
                rows[std::size_t(signal.set_reset_line)] = true;
        }
        std::vector<std::array<std::optional<ClockUse>, 4>> clocks(layout_.blocks());
        std::vector<std::array<std::optional<bool>, 3>> inverted(layout_.blocks());
        for (auto& signal : signals_) {
            if (!signal.data.present())
                continue;
            if (std::find(signal.placed_terms.begin(), signal.placed_terms.end(), false) != signal.placed_terms.end())
                throw LogicError("a product term of " + signal.name + " has no row: Term record missing");
            const unsigned b              = unsigned(signal.cell) / cells;
            auto& word                    = physical_.blocks[b].macrocells[unsigned(signal.cell) % cells];
            word.xor_term                 = !signal.exclusive.present();
            word.polarity                 = signal.data.inverted;
            word.clock                    = 3;
            word.set_reset                = 3;
            word.preset                   = signal.storage != Storage::Latch;
            const auto set_reset_polarity = [&](unsigned line, bool complemented, const std::string& user) {
                auto& held = inverted[b][line];
                if (complemented && line == 0)
                    throw LogicError(user + ": RI0 cannot be complemented");
                if (held && *held != complemented)
                    throw LogicError("RI" + std::to_string(line) + " of block " + block_name(b) +
                                     " serves functions of both polarities");
                held = complemented;
            };
            if (signal.storage == Storage::Register) {
                register_clock(signal, b, clocks[b]);
                word.clock = std::uint8_t(signal.clock_line >= 0 ? signal.clock_line : signal.clock_term);
                if (const auto* function = set_reset(signal)) {
                    if (signal.set_reset_line < 0)
                        throw LogicError(signal.name + " has no set/reset line: Control record missing");
                    const auto line = unsigned(signal.set_reset_line);
                    word.set_reset  = std::uint8_t(line);
                    word.preset     = function == &signal.preset;
                    claim(b, row_ri0 + line, function_content(b, *function));
                    set_reset_polarity(line, function->inverted, function->label);
                } else {
                    // A register without set and reset gets a reset that
                    // is constant 0, in the first of RI0 to RI2 that holds
                    // no other term.
                    const auto free = std::find(occupied[b].begin(), occupied[b].end(), false);
                    if (free == occupied[b].end())
                        throw LogicError("block " + block_name(b) + " has no set/reset term left for the register " +
                                         signal.name + ", which has neither set nor reset");
                    const auto line = unsigned(free - occupied[b].begin());
                    word.set_reset  = std::uint8_t(line);
                    word.preset     = 0;
                    claim(b, row_ri0 + line, Content::Zero, "the register " + signal.name + " without set and reset");
                    set_reset_polarity(line, false, signal.name);
                }
            } else if (signal.storage == Storage::Latch) {
                if (signal.latch_term < 0)
                    throw LogicError(signal.clock.label + " has no control term: Control record missing");
                claim(b, row_ri2, function_content(b, signal.clock));
                set_reset_polarity(2, signal.clock.inverted, signal.clock.label);
            }
            // A pin's macrocell drives the pin, through an enable term if
            // it has one. A node drives nothing, unless logic reads it
            // through its pad.
            if (signal.output_enable.present()) {
                if (signal.output_term < 0)
                    throw LogicError(signal.output_enable.label + " has no control term: Control record missing");
                claim(b, row_oe0 + unsigned(signal.output_term), function_content(b, signal.output_enable));
                word.output_enable = std::uint8_t(1 + signal.output_term);
            } else {
                word.output_enable = !signal.node || signal.pad_read ? 0 : 3;
            }
        }
        for (unsigned b = 0; b < layout_.blocks(); ++b) {
            block_word(b, clocks[b], inverted[b]);
            rest_latches(b, clocks[b]);
        }
    }

    void register_clock(const Signal& signal, unsigned b, std::array<std::optional<ClockUse>, 4>& clocks)
    {
        ClockUse use;
        use.user = signal.name;
        if (signal.clock_term >= 0) {
            // The product term CK0 or CK3; only CK0 can be complemented.
            if (signal.enable.present())
                throw LogicError(signal.name + ": a register on a product-term clock has no clock enable");
            if (signal.clock.inverted && signal.clock_term != 0)
                throw LogicError(signal.clock.label + ": CK3 cannot be complemented");
            use.rising  = !signal.clock.inverted;
            use.content = function_content(b, signal.clock);
            agree(b, unsigned(signal.clock_term), clocks[std::size_t(signal.clock_term)], use);
            return;
        }
        if (signal.clock_line < 0)
            throw LogicError(signal.name + " has no clock line: Clock or Control record missing");
        const auto line     = unsigned(signal.clock_line);
        const int pin_clock = pin_clock_[std::size_t(b) * 3 + std::min(line, 2u)];
        if (pin_clock < 0)
            throw LogicError("clock line " + std::to_string(line) + " of block " + block_name(b) + ", which " +
                             signal.name + " takes, has no clock pin: PinClock record missing");
        // The clock is one literal of the clock pin's signal: the rising
        // edge, or the falling edge when complemented.
        const auto& rows     = terms(signal.clock);
        const auto& name     = signals_[std::size_t(pin_clock)].name;
        std::size_t literals = 0, column = 0;
        if (!rows.empty())
            for (std::size_t i = 0; i < rows.front().size(); ++i)
                if (rows.front()[i] != '-') {
                    ++literals;
                    column = i;
                }
        if (signal.clock.inverted || literals != 1 || pla_.inputs[column] != name)
            throw LogicError(signal.clock.label + " is not the clock pin " + name + " of clock line " +
                             std::to_string(line) + " of block " + block_name(b));
        use.pin    = true;
        use.rising = rows.front()[column] == '1';
        if ((line == 2 && !use.rising) || (line == 3 && use.rising))
            throw LogicError(signal.name +
                             ": clock line 2 is the rising edge of its clock pin and clock line 3 "
                             "the falling edge");
        if (signal.enable.present()) {
            // CK0 enables line 0, CK1 the rising and CK2 the falling edge of
            // line 1, CK3 lines 2 and 3.
            const int expected = line == 0 ? 0 : line == 1 ? (use.rising ? 1 : 2) : 3;
            if (signal.enable_term < 0)
                throw LogicError(signal.enable.label + " has no control term: Control record missing");
            if (signal.enable_term != expected)
                throw LogicError("CK" + std::to_string(signal.enable_term) + " cannot serve " + signal.enable.label +
                                 ": the enable of that clock is CK" + std::to_string(expected));
            use.content = function_content(b, signal.enable);
        } else {
            use.content.kind = Content::Blank;
        }
        use.content.user = "the clock enable of " + signal.name;
        pin_clock_used_.insert({b, std::min(line, 2u)});
        agree(b, line, clocks[line], use);
    }

    // The clock generator and the set/reset polarities of a block.
    void block_word(unsigned b, const std::array<std::optional<ClockUse>, 4>& clocks,
                    const std::array<std::optional<bool>, 3>& inverted)
    {
        auto& word = physical_.blocks[b].word;
        // Line 0: a clock pin that CK0 enables, or the term CK0. The
        // polarity fuse is 0 for the falling edge and for the complement.
        if (clocks[0]) {
            word.clock0_enable   = clocks[0]->pin;
            word.clock0_polarity = clocks[0]->rising;
            claim(b, row_ck0, clocks[0]->content);
        }
        // Line 1: a clock pin; CK1 enables its rising edge and CK2 its
        // falling edge. The term of the edge that is not used is constant 0.
        if (clocks[1]) {
            claim(b, clocks[1]->rising ? row_ck1 : row_ck2, clocks[1]->content);
            claim(b, clocks[1]->rising ? row_ck2 : row_ck1, Content::Zero,
                  "the unused edge of the clock of " + clocks[1]->user);
        }
        // Lines 2 and 3: the rising and the falling edge of one clock pin,
        // both enabled by CK3; or line 3 is the term CK3 and line 2 has no
        // enable.
        const auto& rising = clocks[2];
        const auto& other  = clocks[3];
        if (other && !other->pin) {
            if (rising && rising->content.kind != Content::Blank)
                throw LogicError("block " + block_name(b) + ": " + rising->user +
                                 " needs CK3 as its clock enable and " + other->user + " as its clock");
            word.clock23_mode = 0;
            claim(b, row_ck3, other->content);
        } else if (rising || other) {
            if (rising && other && !same(rising->content, other->content))
                throw LogicError("block " + block_name(b) + ": " + rising->user + " and " + other->user +
                                 " need different clock enables in CK3");
            claim(b, row_ck3, (rising ? rising : other)->content);
        }
        word.ri1_polarity = !(inverted[1] && *inverted[1]);
        word.ri2_polarity = !(inverted[2] && *inverted[2]);
    }

    // ---- fill ------------------------------------------------------------
    // What the fit does after routing with the array inputs that no term
    // reads and the source elements that nothing reads.
    //
    // A source element is busy when it drives a line, when an array input
    // reads it locally, or when it is the feedback of a macrocell that
    // drives its pin. At this point of the fitter's order a node drives
    // nothing, also one that logic reads through its pad. An array input
    // whose own element is idle and has no pin behind it stays on that
    // element: a macrocell feedback, or a pad that the package does not
    // bond out. Every other input is parked on the first of its seven
    // lines that carries no signal and that an idle element without a pin
    // can drive. The first such element of the segment drives the line,
    // and every input of the segment that is not settled yet and can read
    // the line is parked on it too. An input that finds no line stays on
    // its own element.
    void park()
    {
        constexpr unsigned elements    = Mach5DeviceLayout::elements_per_block;
        constexpr unsigned per_segment = Mach5DeviceLayout::blocks_per_segment;
        std::vector<bool> busy(element_used_.size());
        for (std::size_t at = 0; at < busy.size(); ++at)
            busy[at] = element_used_[at] || element_read_[at];
        for (const auto& signal : signals_)
            if (signal.data.present() && (!signal.node || signal.output_enable.present()))
                busy[std::size_t(signal.cell) / cells * elements + std::size_t(signal.cell) % cells] = true;
        const auto pin_behind = [&](unsigned b, unsigned element) {
            return element >= cells && layout_.pad_pin(b, element - cells) != 0;
        };
        settled_.assign(input_signal_.size(), false);
        for (unsigned b = 0; b < layout_.blocks(); ++b)
            for (unsigned i = 0; i < array_inputs; ++i) {
                const auto at = std::size_t(b) * array_inputs + i;
                settled_[at]  = input_signal_[at] >= 0 || (!busy[at] && !pin_behind(b, i));
            }
        std::set<std::pair<unsigned, unsigned>> parked;  // (segment, line)
        for (unsigned b = 0; b < layout_.blocks(); ++b) {
            const unsigned segment = b / per_segment;
            const unsigned first   = segment * per_segment;
            for (unsigned i = 0; i < array_inputs; ++i) {
                if (settled_[std::size_t(b) * array_inputs + i])
                    continue;
                for (unsigned n = 0; n < Mach5DeviceLayout::level1_choices; ++n) {
                    const unsigned line = layout_.level1_line(b, i, n);
                    if (lines_.count({segment, line}) || parked.count({segment, line}))
                        continue;
                    int driver = -1, select = -1;
                    for (unsigned at = first * elements; at < (first + per_segment) * elements && driver < 0; ++at) {
                        if (busy[at] || pin_behind(at / elements, at % elements))
                            continue;
                        select = choice(Mach5DeviceLayout::level2_choices, line, [&](unsigned choice) {
                            return layout_.level2_line(at / elements, at % elements, choice);
                        });
                        if (select >= 0)
                            driver = int(at);
                    }
                    if (driver < 0)
                        continue;
                    busy[std::size_t(driver)] = true;
                    parked.insert({segment, line});
                    physical_.blocks[unsigned(driver) / elements].level2_selects[unsigned(driver) % elements] =
                        std::uint8_t(select);
                    for (unsigned at = first * array_inputs; at < (first + per_segment) * array_inputs; ++at) {
                        if (settled_[at])
                            continue;
                        const int listen = choice(Mach5DeviceLayout::level1_choices, line, [&](unsigned choice) {
                            return layout_.level1_line(at / array_inputs, at % array_inputs, choice);
                        });
                        if (listen < 0)
                            continue;
                        settled_[at]                                                          = true;
                        physical_.blocks[at / array_inputs].level1_selects[at % array_inputs] = std::uint8_t(listen);
                    }
                    break;
                }
            }
        }
    }

    // What the fit writes into a row of a cluster that holds no term: nothing,
    // or constant 0 because the cluster belongs to a function or because a
    // macrocell with logic had to take it.
    enum class Idle : std::uint8_t
    {
        Blank,
        Function,
        Low
    };
    struct IdleRows
    {
        Idle first = Idle::Blank;  // term 0
        Idle rest  = Idle::Blank;  // terms 1 to 3
    };

    // Where the clusters that carry no term are steered, and what goes
    // into the rows of every cluster that hold none.
    //
    // Term 0 of a cluster is the XOR input of the cluster's own macrocell
    // if that macrocell uses it, else it goes with terms 1 to 3. A cluster
    // of a function belongs to the function: its rows without a term are
    // constant 0. For the other clusters the fitter goes through the
    // macrocells without logic in a fixed order and gives each one every
    // cluster in its reach that is still free; clusters 0 to 2 keep the
    // erased field, which reaches no macrocell. The rows of these clusters
    // stay blank. What is left then can go to macrocells with logic only.
    // Macrocells 15, 7 and 3 take it, in that order: clusters 3 to 15 with
    // the erased field, which names macrocell 7 or 15 there, and clusters
    // 0 to 2 with the field of macrocell 3. Their rows are constant 0.
    std::array<IdleRows, cells> steer_clusters(unsigned b)
    {
        static const std::array<unsigned, cells> order{15, 7, 3, 14, 13, 6, 5, 11, 12, 4, 10, 9, 2, 1, 8, 0};
        using Table = std::array<std::array<bool, cells>, cells>;
        // [macrocell][cluster]: terms 1 to 3 of the cluster can still go to
        // the macrocell; term 0 of the cluster can.
        Table rest{}, first{};
        for (unsigned cell = 0; cell < cells; ++cell) {
            const auto reach = mach5_steering_clusters(cell);
            for (unsigned c = reach.first; c <= reach.last; ++c)
                rest[cell][c] = first[cell][c] = true;
        }
        const auto take = [](Table& table, unsigned cell, unsigned c) {
            for (unsigned other = 0; other < cells; ++other)
                if (other != cell)
                    table[other][c] = false;
        };
        // The fitter takes a cluster as free for a macrocell when it is
        // free for a neighbour of the macrocell too.
        const auto open = [&](unsigned cell, unsigned c) {
            if (!rest[cell][c])
                return false;
            return cell == 0           ? rest[1][c]
                   : cell == cells - 1 ? rest[cells - 2][c]
                                       : rest[cell - 1][c] || rest[cell + 1][c];
        };
        const auto logic     = [&](unsigned cell) { return cell_owner_[std::size_t(b) * cells + cell]; };
        const auto exclusive = [&](unsigned cell) {
            return logic(cell) >= 0 && signals_[std::size_t(logic(cell))].exclusive.present();
        };
        std::array<IdleRows, cells> rows;
        auto& words = physical_.blocks[b].macrocells;
        for (unsigned cell = 0; cell < cells; ++cell)
            if (exclusive(cell)) {
                take(first, cell, cell);
                rows[cell].first = Idle::Function;
            }
        for (unsigned c = 0; c < cells; ++c) {
            const int owner = cluster_owner_[std::size_t(b) * cells + c];
            if (owner < 0)
                continue;
            const unsigned cell = unsigned(signals_[std::size_t(owner)].cell) % cells;
            take(rest, cell, c);
            rows[c].rest = Idle::Function;
            if (exclusive(c)) {
                take(first, c, c);
            } else {
                take(first, cell, c);
                rows[c].first = Idle::Function;
            }
        }
        for (const unsigned cell : order) {
            if (logic(cell) >= 0)
                continue;
            for (unsigned c = 0; c < cells; ++c)
                if (open(cell, c)) {
                    take(rest, cell, c);
                    words[c].steer = std::uint8_t(c < 3 ? 7 : cell % 8);
                    if (rows[c].first == Idle::Blank)
                        take(first, cell, c);
                }
        }
        for (std::size_t n = 0; n < 3; ++n) {
            const unsigned cell = order[n];
            for (unsigned c = 0; c < cells; ++c)
                if (open(cell, c)) {
                    take(rest, cell, c);
                    if (c < 3)
                        words[c].steer = std::uint8_t(cell % 8);
                    if (rows[c].first == Idle::Blank)
                        take(first, cell, c);
                    if (rows[c].rest == Idle::Blank) {
                        rows[c].rest = Idle::Low;
                        if (words[c].steer != 0 && rows[c].first == Idle::Blank)
                            rows[c].first = Idle::Low;
                    }
                }
        }
        // Term 0 of a cluster that is still its own macrocell's, without
        // being that macrocell's XOR term.
        for (unsigned cell = 0; cell < cells; ++cell)
            if (logic(cell) >= 0 && first[cell][cell] && rows[cell].first == Idle::Blank)
                rows[cell].first = Idle::Low;
        return rows;
    }

    // The rows of the clusters that hold no product term of a sum: the XOR
    // term of a macrocell, constant 0, or nothing.
    void fill_clusters()
    {
        for (unsigned b = 0; b < layout_.blocks(); ++b) {
            const auto rows = steer_clusters(b);
            for (unsigned c = 0; c < cells; ++c) {
                const int target     = mach5_steering_target(c, physical_.blocks[b].macrocells[c].steer);
                const int fed        = target < 0 ? -1 : cell_owner_[std::size_t(b) * cells + unsigned(target)];
                const int own        = cell_owner_[std::size_t(b) * cells + c];
                const bool exclusive = own >= 0 && signals_[std::size_t(own)].exclusive.present();
                for (unsigned k = 0; k < cluster_terms; ++k) {
                    const unsigned r = control_terms + c * cluster_terms + k;
                    const auto idle  = k ? rows[c].rest : rows[c].first;
                    if (k == 0 && exclusive) {
                        if (content(b, r).kind != Content::Free)
                            throw LogicError("row " + row_name(r) + " of block " + block_name(b) +
                                             " is the XOR input of " + signals_[std::size_t(own)].name);
                        claim(b, r, function_content(b, signals_[std::size_t(own)].exclusive));
                    } else if (content(b, r).kind != Content::Free) {
                        continue;
                    } else if (idle != Idle::Blank) {
                        claim(b, r, Content::Zero,
                              fed >= 0 ? "the sum of " + signals_[std::size_t(fed)].name + ", which has no term there"
                                       : "a cluster that adds to no sum");
                    } else if (fed >= 0) {
                        // The fill must not change the logic: a blank row
                        // would add logic 1 to the sum.
                        throw LogicError("row " + row_name(r) + " of block " + block_name(b) +
                                         " would stay blank in the sum of " + signals_[std::size_t(fed)].name);
                    }
                }
            }
        }
    }

    // A latch has no clock: its enable is RI2. On the dies with fewer than
    // five segments it gets a clock line all the same, as if it were a
    // register on the rising edge of the first clock pin whose clock enable is
    // constant 0. The fitter gives out the clock lines of a block to the
    // registers on product-term clocks first, then to the registers on clock
    // pins and to the latches in the order of their macrocells. A latch
    // therefore sees the lines of the registers below it. It shares a line
    // that rests on the first clock pin with its enable at constant 0; else it
    // takes a free line: 2 unless line 3 is the term CK3, then 0, then 1.
    void rest_latches(unsigned b, const std::array<std::optional<ClockUse>, 4>& clocks)
    {
        if (layout_.segments >= 5)
            return;
        const bool term0 = clocks[0] && !clocks[0]->pin;
        const bool term3 = clocks[3] && !clocks[3]->pin;
        // Lines in use at this point of the fitter's order. Both edges of
        // one clock pin are set up before the macrocells are visited.
        std::array<bool, 4> used{term0, false, false, term3};
        if (clocks[2] && clocks[3] && clocks[3]->pin)
            used[2] = used[3] = true;
        // The clock pin of each selector, and the terms CK0 to CK3 that are
        // constant 0: the unused edge of line 1, and the enables of the
        // lines that latches rest on.
        std::array<int, 3> pin{};
        for (unsigned selector = 0; selector < 3; ++selector) {
            const int source = pin_clock_[std::size_t(b) * 3 + selector];
            pin[selector]    = source < 0 ? -1 : signals_[std::size_t(source)].clock_pin;
        }
        std::array<bool, 4> low{};
        if (clocks[1])
            low[clocks[1]->rising ? 2 : 1] = true;
        bool rising0 = true;
        for (unsigned cell = 0; cell < cells; ++cell) {
            const int owner = cell_owner_[std::size_t(b) * cells + cell];
            if (owner < 0)
                continue;
            const auto& signal = signals_[std::size_t(owner)];
            if (signal.storage == Storage::Register && signal.clock_line >= 0) {
                used[std::size_t(signal.clock_line)] = true;
                if (signal.clock_line == 3)
                    used[2] = true;
                if (signal.clock_line == 0)
                    rising0 = clocks[0]->rising;
            }
            if (signal.storage != Storage::Latch)
                continue;
            unsigned line = 0;
            if (used[2] && !term3 && pin[2] == 0 && low[3])
                line = 2;
            else if (used[0] && !term0 && pin[0] == 0 && rising0 && low[0])
                line = 0;
            else if (used[1] && pin[1] == 0 && low[1])
                line = 1;
            else if (!used[2] && !term3)
                line = 2;
            else if (!used[0])
                line = 0;
            else if (!used[1])
                line = 1;
            else
                throw LogicError("block " + block_name(b) + " has no clock line left for the latch " + signal.name +
                                 " to rest on");
            physical_.blocks[b].macrocells[cell].clock = std::uint8_t(line);
            if (used[line])
                continue;
            // A new line: its selector takes the first clock pin and its
            // enable is constant 0.
            used[line]                               = true;
            pin[line]                                = 0;
            physical_.blocks[b].word.pin_clock[line] = 0;
            resting_.insert({b, line});
            const std::string user = "the clock line that the latch " + signal.name + " rests on";
            if (line == 0) {
                rising0 = true;
                low[0]  = true;
                claim(b, row_ck0, Content::Zero, user);
            } else if (line == 1) {
                low[1] = low[2] = true;
                claim(b, row_ck1, Content::Zero, user);
                claim(b, row_ck2, Content::Zero, user);
            } else {
                low[3] = true;
                claim(b, row_ck3, Content::Zero, user);
            }
        }
    }

    // A pin-clock selector that no clock line uses names a clock pin all the
    // same. All of them get the first clock pin that is neither the clock of a
    // block nor read as a signal. If there is none, they take in turn the
    // clock pins that are read as signals but are no clock of a block, or all
    // four in turn if there is none of those either.
    void fill_pin_clocks()
    {
        for (unsigned b = 0; b < layout_.blocks(); ++b)
            for (unsigned selector = 0; selector < 3; ++selector)
                if (pin_clock_[std::size_t(b) * 3 + selector] >= 0 && !pin_clock_used_.count({b, selector}))
                    throw LogicError("no register of block " + block_name(b) + " takes the clock pin of " +
                                     signals_[std::size_t(pin_clock_[std::size_t(b) * 3 + selector])].name +
                                     ", which a PinClock record gives it");
        std::array<bool, 4> clock{}, read{};
        const auto taken = [&](unsigned b, unsigned selector) {
            return pin_clock_used_.count({b, selector}) || resting_.count({b, selector});
        };
        for (unsigned b = 0; b < layout_.blocks(); ++b)
            for (unsigned selector = 0; selector < 3; ++selector)
                if (taken(b, selector))
                    clock[physical_.blocks[b].word.pin_clock[selector]] = true;
        std::vector<std::uint8_t> ring;
        int spare = -1;
        for (unsigned k = 0; k < 4; ++k) {
            read[k] = physical_.clock_selects[k] != Mach5DeviceLayout::unconnected;
            if (!clock[k] && !read[k] && spare < 0)
                spare = int(k);
            if (!clock[k] && read[k])
                ring.push_back(std::uint8_t(k));
        }
        if (ring.empty())
            ring = {0, 1, 2, 3};
        std::size_t next = 0;
        for (unsigned b = 0; b < layout_.blocks(); ++b)
            for (unsigned selector = 0; selector < 3; ++selector)
                if (!taken(b, selector))
                    physical_.blocks[b].word.pin_clock[selector] =
                        spare >= 0 ? std::uint8_t(spare) : ring[next++ % ring.size()];
    }

    // The electrical fuses. A block with logic runs at High and its macrocells
    // with logic have the fast slew rate, unless a record says otherwise; a
    // block without logic is at Low and its macrocells are slow. The turbo
    // fuse is set unless every block is at Low.
    void electrical()
    {
        for (unsigned b = 0; b < layout_.blocks(); ++b) {
            auto& fields = physical_.blocks[b];
            bool logic   = false;
            for (unsigned cell = 0; cell < cells; ++cell) {
                if (cell_owner_[std::size_t(b) * cells + cell] < 0)
                    continue;
                logic = true;
                if (!slew_set_[std::size_t(b) * cells + cell])
                    fields.fast_slew[cell] = 1;
            }
            if (!logic && power_line_[b])
                throw LogicError("placement line " + std::to_string(power_line_[b]) + ": block " + block_name(b) +
                                 " holds no logic: its power level is Low");
            if (logic && !power_line_[b])
                fields.power = Mach5Power::High;
            if (fields.power != Mach5Power::Low)
                physical_.turbo = 1;
        }
    }

    // ---- the rest --------------------------------------------------------
    // The terms of the rows. A row that is constant 0 holds both literals of
    // two array inputs: the two lowest ones of its block that are read,
    // kept on their own element or parked. Should a block have fewer than
    // two of those, the next array input of a count that runs over all
    // such rows of the device is taken.
    void write_rows()
    {
        unsigned count = 0;
        for (unsigned b = 0; b < layout_.blocks(); ++b) {
            auto& fields = physical_.blocks[b];
            std::array<int, 2> zero{-1, -1};
            for (unsigned i = 0, found = 0; i < array_inputs && found < zero.size(); ++i)
                if (settled_[std::size_t(b) * array_inputs + i])
                    zero[found++] = int(i);
            std::array<bool, array_inputs> read{};
            for (unsigned r = 0; r < term_rows; ++r) {
                const auto& held = content(b, r);
                auto& term = r < control_terms ? fields.control_terms[r] : fields.cluster_terms[r - control_terms];
                if (held.kind == Content::Product) {
                    term = held.term;
                    for (unsigned i = 0; i < array_inputs; ++i)
                        read[i] = read[i] || term[i] != Literal::DontCare;
                }
                if (held.kind != Content::Zero)
                    continue;
                for (const int input : zero)
                    term[input >= 0 ? unsigned(input) : count++ % array_inputs] = Literal::Contradiction;
            }
            // An array input that carries a signal is no free one for the
            // rules above: a product term must read it.
            for (unsigned i = 0; i < array_inputs; ++i) {
                const int carried = input_signal_[std::size_t(b) * array_inputs + i];
                if (carried >= 0 && !read[i])
                    throw LogicError("array input " + std::to_string(i) + " of block " + block_name(b) + " reads " +
                                     signals_[std::size_t(carried)].name + ", which no product term of the block uses");
            }
        }
    }

    const Design& design_;
    const FitterPla& pla_;
    const Mach5DeviceLayout& layout_;
    Mach5Physical physical_;
    std::vector<Signal> signals_;
    std::map<std::string, int> index_;
    std::vector<Content> rows_;    // [term_rows * block + row]
    std::vector<int> cell_owner_;  // signal with logic on each macrocell
    std::vector<int> pad_owner_;   // signal on the pin of each pad
    std::array<int, 4> clock_owner_{-1, -1, -1, -1};
    std::vector<int> cluster_owner_;  // signal that each cluster serves
    std::vector<int> input_signal_;   // signal on each array input
    std::vector<bool> settled_;       // array inputs that are read, kept on their own element or parked
    std::map<std::pair<unsigned, int>, unsigned> signal_input_;  // (block, signal) -> array input
    std::vector<bool> element_used_;                             // source elements that drive a line
    std::vector<bool> element_read_;                             // source elements that an array input reads locally
    std::map<std::pair<unsigned, unsigned>, Line> lines_;        // (segment, line)
    std::map<unsigned, LongLine> long_lines_;
    std::vector<int> pin_clock_;                              // signal of each pin-clock selector
    std::set<std::pair<unsigned, unsigned>> pin_clock_used_;  // (block, selector) that a register takes
    bool placed_ = false;                                     // run() has set every place
    std::set<std::pair<unsigned, unsigned>> resting_;         // (block, selector) that a latch rests on
    std::vector<unsigned> power_line_;                        // line of the Power record of each block, 0 for none
    std::vector<bool> slew_set_;                              // by macrocell
    std::string chosen_;                                      // the records that the fitter chose itself
    Mach5RouteLimits route_limits_;
};
}  // namespace

namespace {
// What is known of a fit when it is refused, for its report.
struct Refused
{
    std::optional<Mach5ReportData> known;
    bool placed = false;           // every signal has its place
    std::vector<unsigned> blocks;  // the blocks that the router names
};

FuseImage fit_design(const Design& given, const FitterOptions& fitting, Refused& refused)
{
    const auto selection = mach5_select(given.device);
    if (!selection.part)
        throw LogicError("unsupported device " + given.device);
    if (!fitting.supplied_pla)
        throw LogicError("MACH 5 devices are fitted from a PLA");
    const auto& layout = mach5_device_layout(selection.part->device);
    auto design        = given;
    const auto pla     = without_toggles(*fitting.supplied_pla, design);
    const auto records = read_records(fitting.use_saved_placement ? fitting.saved_placement : std::string{});
    auto chosen_fit    = std::make_unique<PlacedFit>(design, pla, selection);
    Mach5Physical physical;
    std::string places;  // the places that the fitter chose, as records
    PlacedFit stated(design, pla, selection);
    // Keeps what a refused fit got to.
    const auto keep = [&](const PlacedFit& fit, const LogicError& error) {
        if (!fitting.mach5_report)
            return;
        refused.known     = fit.known();
        refused.placed    = fit.placed();
        const auto* route = dynamic_cast<const Mach5RouteError*>(&error);
        refused.blocks    = route ? route->blocks : std::vector<unsigned>{};
    };
    if (!stated.state_places(records)) {
        try {
            physical = chosen_fit->run(records);
        } catch (const LogicError& error) {
            keep(*chosen_fit, error);
            throw;
        }
    } else {
        // The fitter chooses the places that are open. The records of the
        // other groups name blocks and rows, which follow from the places.
        for (const auto& record : records)
            if (record.kind != "PIN" && record.kind != "NODE" && record.kind != "POWER" && record.kind != "SLEW")
                record.fail(
                    "a placement that leaves the place of a signal open states Pin, Node, Power and Slew "
                    "records only");
        Mach5Placer placer(layout, stated.place_signals(),
                           [&](const Mach5BlockContent& content, const std::array<int, 4>& clock_signals) {
                               return stated.block_limit(content, clock_signals);
                           });
        // Every placement that the placer offers is fitted and routed. A
        // placement that the router refuses is relieved in the blocks that
        // the router names and routed again; when that is of no use the
        // next placement follows. The routings of one design are bounded.
        constexpr unsigned routing_limit = 64;
        unsigned placements = 0, routings = 0;
        std::string refusal;
        bool fitted = false;
        for (auto placement = placer.next(); placement && !fitted && routings < routing_limit;) {
            ++placements;
            unsigned moves = 0;
            while (placement && !fitted && routings < routing_limit) {
                const auto chosen = stated.place_records(*placement);
                auto all          = records;
                all.insert(all.end(), chosen.begin(), chosen.end());
                chosen_fit = std::make_unique<PlacedFit>(design, pla, selection);
                chosen_fit->limit_routing({250, 1});
                ++routings;
                try {
                    physical = chosen_fit->run(std::move(all));
                } catch (const Mach5RouteError& error) {
                    keep(*chosen_fit, error);
                    refusal   = error.what();
                    placement = error.blocks.empty() ? std::nullopt : placer.relieve(error.blocks);
                    ++moves;
                    continue;
                } catch (const LogicError& error) {
                    keep(*chosen_fit, error);
                    throw;
                }
                fitted = true;
                places = "; Places chosen by the fitter: " + std::to_string(placement->blocks) + " blocks, " +
                         std::to_string(placement->crossing) + " signals read outside their segment, blocks of " +
                         std::to_string(placement->target) + " signals in order " + std::to_string(placement->variant) +
                         ", placement " + std::to_string(placements) + ", functions moved for the router " +
                         std::to_string(moves) + "\n";
                for (const auto& record : chosen)
                    places += record.chosen + "\n";
            }
            if (!fitted)
                placement = placer.next();
        }
        if (!fitted && !placements) {
            if (fitting.mach5_report)
                refused.known = stated.known();
            throw LogicError("the design cannot be placed on " + selection.number + ": " + placer.failure());
        }
        if (!fitted)
            throw LogicError("the design cannot be fitted to " + selection.number + ": the router refused " +
                             std::to_string(placements) + (placements == 1 ? " placement" : " placements") + " in " +
                             std::to_string(routings) + (routings == 1 ? " routing" : " routings") +
                             ". The last refusal: " + refusal);
    }
    const auto& fit = *chosen_fit;
    if (fitting.used_placement) {
        // The placement as given, then what the fitter added to it.
        auto& text = *fitting.used_placement;
        text       = fitting.use_saved_placement ? fitting.saved_placement : std::string{};
        if (!text.empty() && text.back() != '\n')
            text += '\n';
        text += places + fit.chosen();
    }
    if (fitting.pull_up && selection.part->family != Mach5Family::M5A)
        fitting.warn("pull-up: " + selection.number + " has no pull-up option");
    physical.pull_up = fitting.pull_up && selection.part->family == Mach5Family::M5A;
    if (!design.signature.empty())
        fitting.warn("SIGNATURE is not written for MACH 5 devices");
    if (!design.groups.empty())
        fitting.warn("GROUP records are not used for MACH 5 devices: the placement states power and slew rate");
    auto image         = encode_mach5(layout, selection.part->family, physical, design.chip);
    image.device_label = selection.number;
    fit.notes(image);
    fit.simulation(image);
    if (fitting.mach5_report) {
        auto data                  = fit.report();
        data.name                  = fitting.mach5_report->name;
        data.timestamp             = fitting.mach5_report->timestamp;
        data.part                  = selection.part;
        data.part_number           = selection.number;
        data.placement_file        = fitting.use_saved_placement;
        const auto chose           = [&](const char* group) { return fit.chosen().find(group) != std::string::npos; };
        data.chosen_places         = !places.empty();
        data.chosen_clusters       = chose("; Clusters chosen");
        data.chosen_controls       = chose("; Control terms chosen");
        data.chosen_clocks         = chose("; Clock lines chosen");
        data.chosen_routes         = chose("; Routes chosen");
        fitting.mach5_report->text = render_mach5_report(data);
        fitting.mach5_report->placement = render_mach5_place_report(data);
        fitting.mach5_report->timing    = render_mach5_timing_report(data);
    }
    return image;
}
}  // namespace

FuseImage fit_mach5_placed(const Design& design, const FitterOptions& fitting)
{
    Refused refused;
    if (!fitting.mach5_report)
        return fit_design(design, fitting, refused);
    try {
        return fit_design(design, fitting, refused);
    } catch (const LogicError& error) {
        // A fit that is refused leaves a report with the refusal and with
        // what the fit got to.
        auto& report = *fitting.mach5_report;
        if (refused.known) {
            const auto selection       = mach5_select(design.device);
            refused.known->name        = report.name;
            refused.known->timestamp   = report.timestamp;
            refused.known->part        = selection.part;
            refused.known->part_number = selection.number;
        }
        report.text =
            render_mach5_failure_report(report.name, report.timestamp, design.device, error.what(),
                                        refused.known ? &*refused.known : nullptr, refused.placed, refused.blocks);
        throw;
    }
}
}  // namespace machxl
