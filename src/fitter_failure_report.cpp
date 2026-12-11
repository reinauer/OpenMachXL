#include "fitter_failure_report.hpp"
#include "pla_text.hpp"
#include "device_family.hpp"
#include "frontend.hpp"
#include <algorithm>
#include <map>
#include <set>
#include <sstream>
#include <stdexcept>
#include <utility>

namespace machxl {
namespace {
struct Column
{
    std::string name, kind;
    unsigned terms = 0;
    std::set<std::string> fanins;
    bool negative                     = false;
    std::vector<std::string> products = {};
};
// The columns of the optimized PLA under the signal names of the design.
std::vector<Column> read_pla_columns(const Design& design, const std::string& optimized_pla)
{
    std::map<std::string, std::string> original_names;
    for (const auto& alias : pla_signal_aliases(design))
        original_names[alias.second] = alias.first;
    std::vector<std::string> inputs;
    std::vector<Column> columns;
    const auto pla = parse_pla_text(optimized_pla);
    for (const auto& label : pla.inputs)
        inputs.push_back(original_names.at(label));
    for (unsigned c = 0; c < pla.outputs.size(); ++c) {
        auto token          = pla.outputs[c];
        const bool negative = token.find('-') != std::string::npos;
        token = strip_pla_phase(token);
        const auto dot  = token.find('.');
        const auto name = token.substr(0, dot);
        columns.push_back(
            {original_names.at(name), dot == std::string::npos ? "COM" : token.substr(dot + 1), 0, {}, negative});
        // The rows of a PLA without inputs carry no product to report.
        if (inputs.empty())
            continue;
        for (const auto& pattern : pla.terms[c]) {
            ++columns[c].terms;
            columns[c].products.push_back(pattern);
            for (unsigned i = 0; i < inputs.size(); ++i)
                if (pattern[i] != '-')
                    columns[c].fanins.insert(inputs[i]);
        }
    }
    return columns;
}
// The report observations of one retained partition. The stages fill
// `result` in the order capture_fitter_partition_state() calls them.
struct PartitionReport
{
    PartitionReport(const FitterReportData& report, const std::vector<Mach111PlaceSignal>& signals,
                    const std::vector<std::size_t>& cluster_signals, const PartitionObservation& partition,
                    const std::map<std::string, unsigned>& ids, const std::map<std::string, unsigned>& feedback_ids);
    void assign_blocks();
    FitterReportNode make_node(unsigned i, unsigned order) const;
    void add_signals();
    void assign_fanout();
    void add_routes();
    void add_failure();
    void count_partitioned();

    const std::vector<Mach111PlaceSignal>& signals;
    const std::vector<std::size_t>& cluster_signals;
    const PartitionObservation& partition;
    const std::map<std::string, unsigned>& ids;
    const std::map<std::string, unsigned>& feedback_ids;
    const Design& design;
    const MachDeviceLayout& d;
    const unsigned ios;
    FitterReportData result;
    std::vector<Column> columns;
    std::map<std::string, const Pin*> declarations;
    std::vector<int> signal_blocks;
};
PartitionReport::PartitionReport(const FitterReportData& report, const std::vector<Mach111PlaceSignal>& signals,
                                 const std::vector<std::size_t>& cluster_signals, const PartitionObservation& partition,
                                 const std::map<std::string, unsigned>& ids,
                                 const std::map<std::string, unsigned>& feedback_ids)
    : signals(signals),
      cluster_signals(cluster_signals),
      partition(partition),
      ids(ids),
      feedback_ids(feedback_ids),
      design(*report.optimized_design),
      d(mach_device_layout(design.device)),
      ios(unsigned(d.io_pins.size()) / d.blocks)
{
    result.optimized_pla    = report.optimized_pla;
    result.optimized_design = report.optimized_design;
    result.blocks.resize(d.blocks);
    columns = read_pla_columns(design, report.optimized_pla);
}
// The block of each partitioned signal, and the fanin and product-term
// clusters of each block.
void PartitionReport::assign_blocks()
{
    for (const auto& pin : design.pins)
        declarations[pin.name] = &pin;
    signal_blocks.assign(signals.size(), -1);
    for (unsigned b = 0; b < partition.members.size(); ++b) {
        auto& block              = result.blocks[b];
        block.fanin              = unsigned(partition.fanins[b].size());
        block.partition_clusters = partition.product_groups[b];
        block.clusters           = partition.product_groups[b];
        // MACH215 has one product-term cluster per two cells, as in the
        // capacity the report prints for a fitted block.
        const unsigned capacity = d.device == "MACH215" ? d.cells / 2 : d.cells;
        block.free_clusters     = capacity > partition.product_groups[b] ? capacity - partition.product_groups[b] : 0u;
        for (unsigned cell = 0; cell < d.cells; ++cell) {
            unsigned available = 0;
            if (d.device != "MACH215" || cell % 2 == 0)
                available += unsigned(mach_steering_clusters(d, int(cell)).size()) * (d.one_hot ? 5u : 4u);
            block.available_terms.push_back(available);
        }
        for (auto cluster : partition.members[b])
            signal_blocks.at(cluster_signals.at(cluster)) = int(b);
    }
}
FitterReportNode PartitionReport::make_node(unsigned i, unsigned order) const
{
    const auto& signal      = signals[i];
    const auto* declaration = declarations.at(signal.name);
    FitterReportNode node;
    node.name            = signal.name;
    node.block           = signal_blocks[i];
    node.traversal_order = order;
    node.pin             = -1;
    node.paired          = !signal.buried;
    node.input_register  = signal.input_register;
    node.implied         = !signal.buried;
    node.logic           = signal.clocked_storage ? 'D' : 'C';
    const auto cluster   = std::find(cluster_signals.begin(), cluster_signals.end(), i);
    if (cluster != cluster_signals.end())
        node.asynchronous = partition.asynchronous.at(unsigned(cluster - cluster_signals.begin()));
    for (const auto& column : columns)
        if (column.name == signal.name) {
            if (!signal.clocked_storage && (column.kind == "C" || column.kind == "RE" || column.kind == "PR"))
                continue;
            const bool data     = column.kind == "COM" || column.kind == "REG" || column.kind == "T" ||
                                  column.kind == "G" || column.kind.compare(0, 4, "XORR") == 0;
            const bool xor_left = column.kind.compare(0, 4, "XORL") == 0;
            if (data) {
                node.product_terms = column.terms;
                node.negative      = !declaration->node && (column.negative != declaration->inverted);
                if (column.kind == "T")
                    node.logic = 'T';
                else if (column.kind == "G")
                    node.logic = 'L';
            }
            if (xor_left)
                node.xor_terms = column.terms;
            if (column.kind == "OE" || column.kind == "RE" || column.kind == "PR") {
                std::string key;
                for (const auto& product : column.products)
                    if (product.find_first_not_of('-') != std::string::npos)
                        key += product + ";";
                if (column.kind == "OE")
                    node.oe_expression = std::move(key);
                else if (column.kind == "RE")
                    node.reset = std::move(key);
                else
                    node.preset = std::move(key);
            }
            if (column.kind != "C" || signal.local_clock)
                for (const auto& name : column.fanins)
                    if (std::find(node.fanins.begin(), node.fanins.end(), name) == node.fanins.end())
                        node.fanins.push_back(name);
            if (data || xor_left)
                for (const auto& name : column.fanins)
                    if (std::find(node.data_fanins.begin(), node.data_fanins.end(), name) == node.data_fanins.end())
                        node.data_fanins.push_back(name);
        }
    return node;
}
// A node for each output and input register, a pin for each pad.
void PartitionReport::add_signals()
{
    const auto block_fanout = [&](std::uint16_t serial) {
        std::set<int> destinations;
        for (unsigned j = 0; j < signals.size(); ++j)
            if (signal_blocks[j] >= 0 &&
                std::find(signals[j].fanins.begin(), signals[j].fanins.end(), serial) != signals[j].fanins.end())
                destinations.insert(signal_blocks[j]);
        return std::int16_t(destinations.size());
    };
    std::vector<FitterOrderKey> order_keys, pad_order_keys;
    for (unsigned i = 0; i < signals.size(); ++i) {
        auto key  = signals[i].order;
        key.block = std::int16_t(signal_blocks[i]);
        pad_order_keys.push_back(key);
        if (d.one_hot && partition.failed_cluster) {
            pad_order_keys.back().fanout_count = block_fanout(std::uint16_t(key.serial));
            // Emit unplaced nodes in logical import order. Registered pads use
            // separate feedback records, ranked by distinct block fanout, products
            // and serial ID rather than the pad's empty fanout.
            if (feedback_ids.count(signals[i].name)) {
                key.type      = 3;
                key.serial    = std::int16_t(feedback_ids.at(signals[i].name));
                key.fixed_pin = -1;
            }
            key.fanout_count = block_fanout(std::uint16_t(key.serial));
        }
        order_keys.push_back(key);
    }
    const auto report_order = fitter_signal_order(order_keys, false);
    std::vector<unsigned> traversal(signals.size());
    for (unsigned i = 0; i < report_order.size(); ++i)
        traversal[report_order[i]] = i;
    const auto pad_order = fitter_signal_order(pad_order_keys, false);
    std::vector<unsigned> pad_traversal(signals.size());
    for (unsigned i = 0; i < pad_order.size(); ++i)
        pad_traversal[pad_order[i]] = i;
    for (unsigned i = 0; i < signals.size(); ++i) {
        const auto& signal      = signals[i];
        const auto* declaration = declarations.at(signal.name);
        if (signal.output || signal.input_register) {
            auto node = make_node(i, traversal[i]);
            if (node.block >= 0) {
                auto& block = result.blocks[unsigned(node.block)];
                if (node.input_register)
                    ++block.input_registers;
                else {
                    ++block.macrocells;
                    block.product_terms += node.product_terms + node.xor_terms;
                }
            }
            result.nodes.push_back(std::move(node));
        }
        if (!declaration->node) {
            FitterReportPin pin;
            pin.name   = signal.name;
            pin.number = declaration->number;
            if (signal.order.type == 9 && signal.assigned_clock_pin)
                pin.number = signal.assigned_clock_pin;
            pin.output          = signal.output;
            pin.input           = !signal.output;
            pin.dedicated_clock = signal.order.type == 9;
            pin.traversal_order = pad_traversal[i];
            if (pin.output) {
                pin.number        = 0;
                pin.block         = signal_blocks[i];
                pin.output_signal = signal.name;
            } else {
                const auto at = std::find(d.io_pins.begin(), d.io_pins.end(), pin.number);
                if (partition.fixed_seed_complete && at != d.io_pins.end())
                    pin.block = int(unsigned(at - d.io_pins.begin()) / ios);
            }
            if (pin.block >= 0)
                ++result.blocks[unsigned(pin.block)].io_pins;
            result.pins.push_back(std::move(pin));
        }
    }
}
void PartitionReport::assign_fanout()
{
    std::map<std::string, std::set<unsigned>> fanout;
    for (const auto& node : result.nodes)
        if (node.block >= 0)
            for (const auto& name : node.fanins)
                fanout[name].insert(unsigned(node.block));
    for (auto& node : result.nodes)
        node.fanout_blocks.assign(fanout[node.name].begin(), fanout[node.name].end());
    for (auto& pin : result.pins) {
        pin.fanout_blocks.assign(fanout[pin.name].begin(), fanout[pin.name].end());
        for (const auto& node : result.nodes)
            if (node.name == pin.output_signal && node.implied && node.logic != 'C')
                pin.fanout_blocks.clear();
    }
}
// The fanin routes and clocks of each block.
void PartitionReport::add_routes()
{
    std::map<unsigned, std::string> names;
    for (const auto& id : ids)
        names[id.second] = id.first;
    for (const auto& id : feedback_ids)
        names[id.second] = id.first;
    for (unsigned b = 0; b < partition.members.size(); ++b) {
        auto& block = result.blocks[b];
        for (auto id : partition.fanins[b]) {
            FitterReportRoute route;
            route.signal        = names.at(id);
            route.logical_id    = id;
            const auto node     = std::find_if(result.nodes.begin(), result.nodes.end(),
                                               [&](const auto& n) { return n.name == route.signal; });
            const auto feedback = feedback_ids.find(route.signal);
            const bool raw_pad  = node != result.nodes.end() && node->implied && node->logic != 'C' &&
                                  feedback != feedback_ids.end() && feedback->second != id;
            if (node != result.nodes.end() && !raw_pad) {
                route.source_block = node->block;
                route.source_cell  = -1;
            } else
                route.source_pin = int(declarations.at(route.signal)->number);
            block.routes.push_back(std::move(route));
        }
        std::set<int> clocks;
        for (auto cluster : partition.clock_members[b]) {
            const auto& user = signals.at(cluster_signals.at(cluster));
            if (d.one_hot && partition.failed_cluster && partition.asynchronous.at(cluster))
                continue;
            if (user.global_clock < 0 || !clocks.insert(user.global_clock).second)
                continue;
            const auto pin    = d.clock_pins.at(unsigned(user.global_clock));
            const auto source = std::find_if(signals.begin(), signals.end(), [&](const auto& s) {
                return s.assigned_clock_pin == pin || s.order.fixed_pin == int(pin) - 1;
            });
            if (source != signals.end())
                block.clocks.push_back({source->name, -1, int(pin), !user.clock_positive});
        }
    }
}
void PartitionReport::add_failure()
{
    FitterReportFailure failure;
    failure.signal = signals.at(cluster_signals.at(*partition.failed_cluster)).name;
    if (!partition.fixed_seed_complete) {
        const auto& failed = signals.at(cluster_signals.at(*partition.failed_cluster));
        if (failed.order.block >= 0)
            failure.fixed_block = failed.order.block;
        else if (failed.fixed_cell >= 0)
            failure.fixed_block = failed.fixed_cell / int(d.cells);
        else {
            const auto pin = std::find(d.io_pins.begin(), d.io_pins.end(), unsigned(failed.order.fixed_pin + 1));
            if (pin != d.io_pins.end())
                failure.fixed_block = int(unsigned(pin - d.io_pins.begin()) / ios);
        }
    }
    failure.block_reasons = partition.failure_reasons;
    for (unsigned i = 0; i < signals.size(); ++i)
        if ((signals[i].output || signals[i].input_register) && signal_blocks[i] < 0)
            failure.remaining_signals.push_back(signals[i].name);
    std::sort(failure.remaining_signals.begin(), failure.remaining_signals.end());
    result.partition_failure = std::move(failure);
}
void PartitionReport::count_partitioned()
{
    // Count one logical record per signal plus each registered output
    // feedback alias. Only records assigned to a block advance the numerator;
    // input-only pins stay outside block lists. The denominator excludes
    // dedicated clocks but includes input-only pins.
    result.partition_total = unsigned(signals.size() + feedback_ids.size());
    for (unsigned i = 0; i < signals.size(); ++i) {
        const auto& signal = signals[i];
        if (signal.order.type == 9) {
            --result.partition_total;
            continue;
        }
        if (signal_blocks[i] >= 0)
            result.partitioned += 1u + unsigned(feedback_ids.count(signal.name));
        else if (!signal.output && !signal.input_register) {
            const auto pin = std::find_if(result.pins.begin(), result.pins.end(),
                                          [&](const auto& p) { return p.name == signal.name; });
            if (pin != result.pins.end() && pin->block >= 0)
                ++result.partitioned;
        }
    }
}
}  // namespace
void capture_fitter_partition_state(FitterReportData& report, const std::vector<Mach111PlaceSignal>& signals,
                                    const std::vector<std::size_t>& cluster_signals,
                                    const PartitionObservation& partition, const std::map<std::string, unsigned>& ids,
                                    const std::map<std::string, unsigned>& feedback_ids)
{
    if (!report.optimized_design)
        throw std::logic_error("Partition report requires captured design");
    PartitionReport state(report, signals, cluster_signals, partition, ids, feedback_ids);
    state.assign_blocks();
    state.add_signals();
    state.assign_fanout();
    state.add_routes();
    if (partition.failed_cluster)
        state.add_failure();
    state.count_partitioned();
    auto& result    = state.result;
    result.complete = true;
    report          = std::move(result);
}
void capture_partition_failure_report(FitterReportData& report, const std::vector<Mach111PlaceSignal>& signals,
                                      const std::vector<std::size_t>& cluster_signals,
                                      const PartitionObservation& partition, const std::map<std::string, unsigned>& ids,
                                      const std::map<std::string, unsigned>& feedback_ids)
{
    if (partition.failed_cluster)
        capture_fitter_partition_state(report, signals, cluster_signals, partition, ids, feedback_ids);
}
}  // namespace machxl
