#include "device_family.hpp"

#include "device_mach5.hpp"

#include <algorithm>
#include <stdexcept>

namespace machxl {
namespace {
void require_valid_encoding(bool valid, const char* message)
{
    if (!valid)
        throw std::invalid_argument(message);
}
const std::vector<MachDeviceLayout>& device_layout_table()
{
    static const auto result = [] {
        // The rows end at oe_constraint_indices; the code below sets the
        // fields that follow.
#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#endif
        std::vector<MachDeviceLayout> data = {
#include "device_family_tables.inc"
        };
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif
        const auto lookup = [&](const std::string& name) -> MachDeviceLayout& {
            const auto found = std::find_if(data.begin(), data.end(),
                                            [&](const auto& item) { return item.device == name; });
            if (found == data.end())
                throw std::logic_error("device tables reference an unknown layout: " + name);
            return *found;
        };
        for (const auto alias : {121u, 131u, 221u, 446u}) {
            const auto source = "MACH" + std::to_string(alias - 1);
            auto item   = lookup(source);
            item.device = "MACH" + std::to_string(alias);
            item.electrical_count = item.electrical_prefix_count + item.blocks * item.cells;
            data.push_back(std::move(item));
        }
        for (auto& item : data) {
            item.die             = item.device;
            item.package         = item.device;
            item.low_power_count = item.electrical_count - item.electrical_prefix_count;
        }
        const auto lattice = [](MachDeviceLayout& item) {
            item.lattice_electrical      = true;
            item.lattice_rules           = true;
            item.electrical_prefix_count = item.zero_hold_bit ? 1 : 0;
            item.electrical_count =
                item.electrical_prefix_count + item.blocks * (1 + item.ios_per_block()) + (item.pull_up ? 1u : 0u);
        };
        // MACH446 writes the Lattice form and follows the Lattice fitter;
        // MACHXL's per-macrocell form and MACHFITR's rules stay available
        // for --compatibility.
        auto& mach446 = lookup("MACH446");
        mach446.legacy_electrical_count = mach446.electrical_count;
        lattice(mach446);
        struct Package
        {
            const char *device, *die;
            unsigned pins;
            bool pull_up;
            std::vector<unsigned> io_pins, dedicated_pins, dedicated_sources, clock_pins;
        };
        static const Package packages[] = {
#include "device_lattice_tables.inc"
        };
        for (const auto& package : packages) {
            auto item = lookup(package.die);
            require_valid_encoding(item.io_pins.size() == package.io_pins.size() &&
                                       item.dedicated_pins.size() == package.dedicated_pins.size() &&
                                       item.clock_pins.size() == package.clock_pins.size(),
                                   "package tables differ from the die");
            item.device                  = package.device;
            item.package                 = item.pins == package.pins && item.io_pins == package.io_pins &&
                                                   item.dedicated_pins == package.dedicated_pins
                                               ? item.die
                                               : item.device;
            item.pins                    = package.pins;
            item.pull_up                 = package.pull_up;
            item.io_pins                 = package.io_pins;
            item.dedicated_pins          = package.dedicated_pins;
            item.dedicated_sources       = package.dedicated_sources;
            item.clock_pins              = package.clock_pins;
            item.legacy_electrical_count = 0;
            item.low_power_count         = item.die == "MACH446" ? item.blocks * item.cells : 0;
            lattice(item);
            data.push_back(std::move(item));
        }
        struct Die
        {
            const char *device, *rules;
            unsigned pins, blocks, slots, rows, fuses;
            bool zero_hold, slew_ascending, output_switch_wraps, pull_up;
            std::vector<unsigned> io_pins, dedicated_pins, dedicated_sources, clock_pins, mux_sources;
            // Address tables as arithmetic runs: start, count, step.
            struct Run
            {
                long start, count, step;
            };
            std::vector<Run> select_runs, product_row_runs, macrocell_word_runs, control_bit_runs;
            std::vector<MachDeviceLayout::FuseSection> sections;
            const char* physical = "";
        };
        const auto expand = [](const std::vector<Die::Run>& runs) {
            std::vector<std::size_t> values;
            for (const auto& run : runs)
                for (long i = 0; i < run.count; ++i)
                    values.push_back(std::size_t(run.start + i * run.step));
            return values;
        };
        static const Die dies[] = {
#include "device_lattice_dies.inc"
        };
        for (const auto& die : dies) {
            const auto selects = expand(die.select_runs), product_rows = expand(die.product_row_runs);
            const auto macrocell_words = expand(die.macrocell_word_runs), control_bits = expand(die.control_bit_runs);
            auto item   = lookup(die.rules);
            item.device = die.device;
            item.die    = die.rules;
            item.package           = die.device;
            item.pins              = die.pins;
            item.blocks            = die.blocks;
            item.slots             = die.slots;
            item.muxes             = unsigned(die.mux_sources.size()) / die.slots;
            item.rows              = die.rows;
            item.fuse_count        = die.fuses;
            item.io_pins           = die.io_pins;
            item.dedicated_pins    = die.dedicated_pins;
            item.dedicated_sources = die.dedicated_sources;
            item.clock_pins        = die.clock_pins;
            item.mux_sources       = {die.mux_sources};
            require_valid_encoding(die.mux_sources.size() == item.muxes * item.slots &&
                                       selects.size() == item.blocks * item.muxes * item.slots &&
                                       product_rows.size() == item.blocks * item.rows &&
                                       macrocell_words.size() == item.blocks * item.cells &&
                                       control_bits.size() == item.blocks * 4,
                                   "die tables differ from its dimensions");
            item.mux_select_addresses.assign(item.blocks, std::vector<std::vector<std::size_t>>(item.muxes));
            item.product_row_addresses.assign(item.blocks, {});
            item.macrocell_word_addresses.assign(item.blocks, {});
            item.control_bit_addresses.assign(item.blocks, {});
            for (unsigned b = 0; b < item.blocks; ++b) {
                for (unsigned mux = 0; mux < item.muxes; ++mux) {
                    const auto first = selects.begin() + (b * item.muxes + mux) * item.slots;
                    item.mux_select_addresses[b][mux].assign(first, first + item.slots);
                }
                const auto rows = product_rows.begin() + b * item.rows;
                item.product_row_addresses[b].assign(rows, rows + item.rows);
                const auto words = macrocell_words.begin() + b * item.cells;
                item.macrocell_word_addresses[b].assign(words, words + item.cells);
                const auto clocks = control_bits.begin() + b * 4;
                item.control_bit_addresses[b].assign(clocks, clocks + 4);
            }
            item.fuse_sections = die.sections;
            // The original geometry fields do not describe these dies.
            item.block_bases.assign(item.blocks, 0);
            item.block_offsets.assign(item.blocks, 0);
            item.macrocell_bases         = {0};
            item.subblock_stride         = 0;
            item.zero_hold_bit           = die.zero_hold;
            item.slew_ascending          = die.slew_ascending;
            item.output_switch_wraps     = die.output_switch_wraps;
            item.pull_up                 = die.pull_up;
            item.physical_device         = die.physical;
            item.legacy_electrical_count = 0;
            item.low_power_count         = 0;
            lattice(item);
            data.push_back(std::move(item));
        }
        return data;
    }();
    return result;
}
void validate_block_index(const MachDeviceLayout& d, unsigned block)
{
    require_valid_encoding(block < d.blocks, "device block out of range");
}
}  // namespace
const MachDeviceLayout& mach_device_layout(const std::string& device)
{
    for (const auto& layout : device_layout_table())
        if (layout.device == device)
            return layout;
    throw std::invalid_argument("physical codec is not implemented for " + device);
}
std::string mach_die(const std::string& device)
{
    for (const auto& layout : device_layout_table())
        if (layout.device == device)
            return layout.die;
    return device;
}
char mach_family(const std::string& device)
{
    if (mach5_select(device).part)
        return '5';
    return device.size() > 4 ? device[4] : '\0';
}
std::string mach_package(const std::string& device)
{
    for (const auto& layout : device_layout_table())
        if (layout.device == device)
            return layout.package;
    return device;
}
std::vector<int> mach_steering_clusters(const MachDeviceLayout& layout, int cell)
{
    const auto& name     = layout.device;
    const bool halves    = name == "MACH110" || name == "MACH111";
    const int cells      = int(layout.cells);
    const auto neighbour = name == "MACH215"                    ? std::vector<int>{0, 2, -2}
                           : name.size() > 4 && name[4] == '1' ? std::vector<int>{0, 1, -1}
                                                                : std::vector<int>{0, 1, 2, -1};
    std::vector<int> result;
    for (int delta : neighbour) {
        const int cluster = cell + delta;
        if (cluster < 0 || cluster >= cells)
            continue;
        if (halves && cluster / (cells / 2) != cell / (cells / 2))
            continue;
        result.push_back(cluster);
    }
    return result;
}
unsigned mach_node_limit(const MachDeviceLayout& layout)
{
    const bool input_registers = layout.die.compare(0, 5, "MACH4") == 0;
    return layout.blocks * layout.cells + 1 + (input_registers ? unsigned(layout.io_pins.size()) : 0u);
}
std::vector<std::string> mach_device_codec_names()
{
    std::vector<std::string> names;
    for (const auto& layout : device_layout_table())
        names.push_back(layout.device);
    std::sort(names.begin(), names.end());
    return names;
}
unsigned MachDeviceLayout::source(unsigned block, unsigned mux, unsigned slot) const
{
    validate_block_index(*this, block);
    require_valid_encoding(mux < muxes && slot < slots, "device mux/slot out of range");
    auto value = mux_sources[legacy110 ? block : 0][mux * slots + slot];
    require_valid_encoding(value != 1000, "device mux slot is unconnected");
    return value;
}
std::uint64_t MachDeviceLayout::mux_code(unsigned mux, unsigned slot) const
{
    require_valid_encoding(mux < muxes && slot < slots, "device mux/slot out of range");
    if (legacy110) {
        if (mux == 16 || mux == 17) {
            require_valid_encoding(slot == 0, "fixed MACH110 mux requires slot zero");
            return 0;
        }
        if (mux < 16) {
            require_valid_encoding(slot < 4, "MACH110 mux slot is unconnected");
            return slot;
        }
        return slot > 1 ? 2 * slot - 1 : slot;
    }
    if (one_hot)
        return mux_select_mask(slots) ^ (std::uint64_t(1) << slot);
    if (device == "MACH211")
        return (slot & 1) * 8 + ((slot & 3) >> 1) + (slot & ~3u) - (slot >> 3) * 6;
    return slots == 12 && slot > 5 ? slot + 2 : slot;
}
std::vector<std::size_t> MachDeviceLayout::mux_addresses(unsigned block, unsigned mux) const
{
    validate_block_index(*this, block);
    require_valid_encoding(mux < muxes, "device mux out of range");
    if (explicit_addresses())
        return mux_select_addresses[block][mux];
    std::vector<std::size_t> addresses;
    if (legacy110) {
        if (mux == 16 || mux == 17)
            return addresses;
        unsigned count = mux < 16 ? 2 : 3;
        int base       = static_cast<int>(block_bases[block] + (mux < 16 ? mux * 2 : 32 + (mux - 18) * 3));
        if (mux >= 8 && mux < 16)
            base += 6;
        if (mux >= 18 && mux < 20)
            base -= 16;
        for (unsigned bit = 0; bit < count; ++bit)
            addresses.push_back(base + mux_planes[bit]);
    } else {
        for (unsigned bit = 0; bit < mux_planes.size(); ++bit) {
            auto stride = device == "MACH111" && bit == 0 ? 1u : 2u;
            addresses.push_back(block_bases[block] + mux * stride + mux_planes[bit] +
                                (one_hot ? block_offsets[block] : 0));
        }
    }
    return addresses;
}
std::size_t MachDeviceLayout::product_address(unsigned block, unsigned row, unsigned mux) const
{
    validate_block_index(*this, block);
    require_valid_encoding(row < rows && mux < muxes, "device product address out of range");
    if (explicit_addresses())
        return product_row_addresses[block][row] + mux * 2;
    // MACH110 stores products in a separate global AND array.
    auto base = legacy110 ? block * rows * muxes * 2
                          : block_bases[block] + muxes * mux_planes.size() * (subblock_stride ? 2 : 1) +
                                subblock_stride * block_offsets[block];
    return base + row * muxes * 2 + mux * 2;
}
unsigned MachDeviceLayout::macrocell_width(unsigned cell) const
{
    require_valid_encoding(cell < cells, "device macrocell out of range");
    return alternate_macrocell_bits && (cell & 1) ? alternate_macrocell_bits : macrocell_bits;
}
std::size_t MachDeviceLayout::macrocell_address(unsigned block, unsigned cell) const
{
    validate_block_index(*this, block);
    require_valid_encoding(cell < cells, "device macrocell out of range");
    if (explicit_addresses())
        return macrocell_word_addresses[block][cell];
    return (legacy110 ? macrocell_bases[block]
                      : block_bases[block] + macrocell_bases[0] + subblock_stride * block_offsets[block]) +
           (alternate_macrocell_bits
                ? (cell / 2) * (macrocell_bits + alternate_macrocell_bits) + (cell & 1) * macrocell_bits
                : cell * macrocell_bits);
}
std::size_t MachDeviceLayout::block_control_address(unsigned block) const
{
    require_valid_encoding(one_hot, "device has no block control field");
    return macrocell_address(block, 0) - 4;
}
std::size_t MachDeviceLayout::block_control_bit(unsigned block, unsigned bit) const
{
    require_valid_encoding(bit < 4, "block control bit out of range");
    if (explicit_addresses())
        return control_bit_addresses[block][bit];
    return block_control_address(block) + bit;
}
MachDevicePhysical empty_mach_device(const MachDeviceLayout& d)
{
    MachDevicePhysical p;
    p.blocks.resize(d.blocks);
    for (auto& b : p.blocks) {
        b.mux_codes.resize(d.muxes);
        b.products.resize(d.rows, std::vector<std::uint8_t>(d.muxes));
        b.macrocell_words.resize(d.cells);
    }
    p.low_power.resize(d.low_power_count);
    p.global_configuration.resize(d.electrical_prefix_count);
    if (d.lattice_electrical) {
        p.block_low_power.resize(d.blocks);
        p.slow_slew.resize(d.io_pins.size());
    }
    return p;
}
FuseImage encode_mach_device(const MachDeviceLayout& d, const MachDevicePhysical& p, const std::string& design)
{
    require_valid_encoding(p.blocks.size() == d.blocks && p.low_power.size() == d.low_power_count &&
                               p.global_configuration.size() == d.electrical_prefix_count,
                           "physical device dimensions differ");
    require_valid_encoding(!p.legacy_electrical || d.legacy_electrical_count, "device has no per-macrocell power form");
    require_valid_encoding(!d.lattice_electrical || p.legacy_electrical ||
                               (p.block_low_power.size() == d.blocks && p.slow_slew.size() == d.io_pins.size()),
                           "physical electrical dimensions differ");
    FuseImage image;
    image.layout = JedecLayout::MachFamily;
    if (d.die == "MACH355" || d.die == "MACH445" || d.die == "MACH446" || d.die == "MACH465" || d.lattice_electrical)
        image.user_code.resize(32);
    image.device    = d.device;
    image.design    = design;
    image.pin_count = d.pins;
    // Spare fuses of explicitly addressed dies stay 1; every owned fuse is
    // written below.
    image.fuses.assign(d.fuse_count, d.explicit_addresses() ? 1 : 0);
    for (unsigned b = 0; b < d.blocks; ++b) {
        const auto& block = p.blocks[b];
        require_valid_encoding(block.mux_codes.size() == d.muxes && block.products.size() == d.rows &&
                                   block.macrocell_words.size() == d.cells,
                               "physical block dimensions differ");
        for (unsigned mux = 0; mux < d.muxes; ++mux) {
            auto addresses = d.mux_addresses(b, mux);
            require_valid_encoding((block.mux_codes[mux] & ~mux_select_mask(unsigned(addresses.size()))) == 0,
                                   "encoded mux exceeds physical width");
            for (unsigned bit = 0; bit < addresses.size(); ++bit)
                image.fuses.at(addresses[bit]) = (block.mux_codes[mux] >> bit) & 1;
        }
        for (unsigned row = 0; row < d.rows; ++row) {
            require_valid_encoding(block.products[row].size() == d.muxes, "physical row dimensions differ");
            for (unsigned mux = 0; mux < d.muxes; ++mux) {
                auto literal = block.products[row][mux];
                require_valid_encoding(literal < 4, "invalid two-bit AND literal");
                auto address                = d.product_address(b, row, mux);
                image.fuses.at(address)     = literal & 1;
                image.fuses.at(address + 1) = literal >> 1;
            }
        }
        if (d.one_hot) {
            require_valid_encoding(block.control_word < 16, "block control exceeds physical width");
            for (unsigned bit = 0; bit < 4; ++bit)
                image.fuses.at(d.block_control_bit(b, bit)) = (block.control_word >> bit) & 1;
        }
        for (unsigned cell = 0; cell < d.cells; ++cell) {
            auto word = block.macrocell_words[cell];
            require_valid_encoding(word < (1u << d.macrocell_width(cell)), "macrocell word exceeds physical width");
            for (unsigned bit = 0; bit < d.macrocell_width(cell); ++bit)
                image.fuses.at(d.macrocell_address(b, cell) + bit) = (word >> bit) & 1;
        }
    }
    image.electrical = p.global_configuration;
    if (d.lattice_electrical && !p.legacy_electrical) {
        const auto ios = d.ios_per_block();
        for (unsigned b = d.blocks; b-- > 0;) {
            image.electrical.push_back(p.block_low_power[b]);
            for (unsigned k = 0; k < ios; ++k)
                image.electrical.push_back(p.slow_slew[b * ios + (d.slew_ascending ? k : ios - 1 - k)]);
        }
        if (d.pull_up)
            image.electrical.push_back(p.pull_up);
    } else
        image.electrical.insert(image.electrical.end(), p.low_power.rbegin(), p.low_power.rend());
    for (auto bit : image.electrical)
        require_valid_encoding(bit < 2, "electrical fuse must be a bit");
    return image;
}
MachDevicePhysical decode_mach_device(const FuseImage& image)
{
    const auto& d = mach_device_layout(image.device);
    const bool legacy = d.legacy_electrical_count && image.electrical.size() == d.legacy_electrical_count;
    require_valid_encoding(image.pin_count == d.pins && image.fuses.size() == d.fuse_count &&
                               (legacy || image.electrical.size() == d.electrical_count),
                           "fuse image dimensions differ from device");
    for (const auto* data : {&image.fuses, &image.electrical})
        for (auto bit : *data)
            require_valid_encoding(bit < 2, "fuse must be a bit");
    auto p = empty_mach_device(d);
    for (unsigned b = 0; b < d.blocks; ++b) {
        auto& block = p.blocks[b];
        for (unsigned mux = 0; mux < d.muxes; ++mux) {
            auto addresses = d.mux_addresses(b, mux);
            for (unsigned bit = 0; bit < addresses.size(); ++bit)
                block.mux_codes[mux] |= std::uint64_t(image.fuses.at(addresses[bit])) << bit;
        }
        for (unsigned row = 0; row < d.rows; ++row)
            for (unsigned mux = 0; mux < d.muxes; ++mux) {
                auto address             = d.product_address(b, row, mux);
                block.products[row][mux] = std::uint8_t(image.fuses.at(address) | (image.fuses.at(address + 1) << 1));
            }
        if (d.one_hot)
            for (unsigned bit = 0; bit < 4; ++bit)
                block.control_word |= image.fuses.at(d.block_control_bit(b, bit)) << bit;
        for (unsigned cell = 0; cell < d.cells; ++cell)
            for (unsigned bit = 0; bit < d.macrocell_width(cell); ++bit)
                block.macrocell_words[cell] |= image.fuses.at(d.macrocell_address(b, cell) + bit) << bit;
    }
    p.global_configuration.assign(image.electrical.begin(), image.electrical.begin() + d.electrical_prefix_count);
    if (d.lattice_electrical && !legacy) {
        const auto ios = d.ios_per_block();
        auto bit       = image.electrical.begin() + d.electrical_prefix_count;
        for (unsigned b = d.blocks; b-- > 0;) {
            p.block_low_power[b] = *bit++;
            for (unsigned k = 0; k < ios; ++k)
                p.slow_slew[b * ios + (d.slew_ascending ? k : ios - 1 - k)] = *bit++;
        }
        if (d.pull_up)
            p.pull_up = *bit;
        for (unsigned cell = 0; cell < p.low_power.size(); ++cell)
            p.low_power[cell] = p.block_low_power[cell / d.cells];
    } else {
        p.legacy_electrical = legacy;
        p.low_power.assign(image.electrical.rbegin(), image.electrical.rend() - d.electrical_prefix_count);
        if (legacy) {
            p.block_low_power.clear();
            p.slow_slew.clear();
        }
    }
    return p;
}
}  // namespace machxl
