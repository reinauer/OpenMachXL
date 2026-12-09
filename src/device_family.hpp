#pragma once
#include "jedec.hpp"
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace machxl {
// Physical wiring and fuse geometry from device descriptions.
// This layer encodes already placed/routed hardware; it chooses no placement.
struct MachDeviceLayout
{
    std::string device;
    unsigned pins, blocks, muxes, slots, rows, cells, macrocell_bits;
    unsigned fuse_count, electrical_count;
    std::vector<unsigned> io_pins;
    std::vector<std::vector<unsigned>> mux_sources;
    std::vector<unsigned> block_bases, macrocell_bases, mux_planes;
    bool legacy110 = false;
    bool one_hot   = false;
    std::vector<unsigned> block_offsets;
    unsigned subblock_stride         = 0;
    unsigned electrical_prefix_count = 0;
    std::vector<unsigned> dedicated_pins, dedicated_sources, clock_pins, oe_product_rows;
    unsigned alternate_macrocell_bits = 0;
    // Device constraint count and per-block constraint record index.
    // A negative count disables the legacy physical OE constraint table.
    int oe_constraint_count = -1;
    std::vector<int> oe_constraint_indices;
    // The die whose fitter rules apply. Packages of a die share its fuse
    // map and differ in their pin tables and electrical fuses.
    std::string die;
    // The device whose package and pinout this one has: the die for the
    // die's own package, else the device itself.
    std::string package;
    // Electrical fuses in the Lattice MACH 4 form: zero hold time, then for
    // each block, the last first, its low-power bit and the slow-slew bits
    // of its I/O cells from the highest down, then the pull-up bit of a
    // MACH 4A part.
    bool lattice_electrical = false;
    bool pull_up            = false;
    // The fitter follows the Lattice fitter where it differs from MACHFITR:
    // on the Lattice parts, and on MACH446 unless --compatibility.
    bool lattice_rules = false;
    // Size of the per-macrocell power record kept for the fitter.
    unsigned low_power_count = 0;
    // Electrical fuse count of MACHXL's per-macrocell form (MACH446 only),
    // written under --compatibility and accepted when reading.
    unsigned legacy_electrical_count = 0;
    // Lattice dies without an input register have no zero-hold-time bit.
    // The 32/32 die lists the slew bits of a block from I/O cell 0 up.
    bool zero_hold_bit  = true;
    bool slew_ascending = false;
    // On a 16-I/O block, I/O cell k takes macrocells k to k + 7 of its
    // half of the block, or, when the switch wraps, of the whole block.
    bool output_switch_wraps = false;
    // Logical devices (the 64/64 parts): the device whose fuse map a fit
    // is written in, after placement on this layout.
    std::string physical_device;
    // Explicit fuse addresses, for dies whose rows hold several fields:
    // select fuse of each mux input [block][mux][slot], column 0 of each
    // product row [block][row], first bit of each macrocell word
    // [block][cell] and the four block clock bits [block][bit]. Fuses that
    // none of them owns are spare and always 1.
    std::vector<std::vector<std::vector<std::size_t>>> mux_select_addresses;
    std::vector<std::vector<std::size_t>> product_row_addresses, macrocell_word_addresses, control_bit_addresses;
    // JEDEC L sections of such dies, rows of `row_width` fuses.
    struct FuseSection
    {
        std::string note;
        std::size_t start;
        unsigned rows, width;
    };
    std::vector<FuseSection> fuse_sections;
    bool explicit_addresses() const { return !mux_select_addresses.empty(); }
    unsigned ios_per_block() const { return unsigned(io_pins.size()) / blocks; }
    std::size_t block_control_bit(unsigned block, unsigned bit) const;
    unsigned macrocell_width(unsigned cell) const;
    unsigned source(unsigned block, unsigned mux, unsigned slot) const;
    std::uint64_t mux_code(unsigned mux, unsigned slot) const;
    std::vector<std::size_t> mux_addresses(unsigned block, unsigned mux) const;
    std::size_t product_address(unsigned block, unsigned row, unsigned mux) const;
    std::size_t macrocell_address(unsigned block, unsigned cell) const;
    std::size_t block_control_address(unsigned block) const;
};
const MachDeviceLayout& mach_device_layout(const std::string& device);
// The die of a MACH device and the device with its pinout; other names are
// returned unchanged.
std::string mach_die(const std::string& device);
// The family of a device as the digit of its name: '1' to '4' for MACH1xx
// to MACH4xx, and '5' for every MACH 5 part, whose names begin with a
// macrocell count or with M5.
char mach_family(const std::string& device);
std::string mach_package(const std::string& device);
// Highest NODE location number. Macrocell nodes are numbered from 2; MACH4
// devices follow them with one input-register node per I/O pin.
unsigned mach_node_limit(const MachDeviceLayout& layout);
// Product-term clusters of a block that the macrocell `cell` can steer to
// itself, as block-local cluster numbers in the device's search order: its
// own first, then the neighbours. MACH215 has a cluster on every second
// cell; MACH110/111 do not steer across the middle of a block.
std::vector<int> mach_steering_clusters(const MachDeviceLayout& layout, int cell);
std::vector<std::string> mach_device_codec_names();
struct MachDevicePhysical
{
    struct Block
    {
        // Encoded selection bits; source-slot conversion is layout.mux_code.
        // Fixed MACH110 muxes16/17 have zero bits and require code zero.
        std::vector<std::uint64_t> mux_codes;
        // Two-bit AND literal:0 contradiction,1 negative,2 positive,3 absent.
        std::vector<std::vector<std::uint8_t>> products;
        std::vector<std::uint16_t> macrocell_words;
        std::uint8_t control_word = 0;  // Four bits on MACH3/4; absent on1/2.
    };
    std::vector<Block> blocks;
    // Physical cell order, ascending block and macrocell. MACHXL E reverses it.
    std::vector<std::uint8_t> low_power;
    std::vector<std::uint8_t> global_configuration;
    // Lattice electrical fuses: one low-power bit per block and one slew
    // bit per I/O cell in layout order (1 = slow).
    std::vector<std::uint8_t> block_low_power;
    std::vector<std::uint8_t> slow_slew;
    std::uint8_t pull_up = 0;
    // Write MACHXL's per-macrocell power form instead (MACH446).
    bool legacy_electrical = false;
};
MachDevicePhysical empty_mach_device(const MachDeviceLayout& layout);
// All select fuses of a mux with `slots` inputs, up to 64.
inline std::uint64_t mux_select_mask(unsigned slots)
{
    return slots >= 64 ? ~std::uint64_t(0) : (std::uint64_t(1) << slots) - 1;
}
FuseImage encode_mach_device(const MachDeviceLayout& layout, const MachDevicePhysical& physical,
                             const std::string& design = {});
MachDevicePhysical decode_mach_device(const FuseImage& image);
}  // namespace machxl
