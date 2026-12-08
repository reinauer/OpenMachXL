#pragma once

#include "jedec.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace machxl {

// MACH 5: the M5, M5A and M5LV parts. A die has two to eight segments of
// four PAL blocks. A block has 16 macrocells with one I/O pad each, 32
// array inputs and 16 product-term clusters of four terms. Signals travel
// through three levels of switches. Level 1 takes each array input from one
// of seven block-interconnect lines of the segment, or from the block
// itself. Level 2 puts a macrocell feedback or a pin on one of three such
// lines. Level 3 joins lines of different segments through the
// segment-interconnect lines of the die.
//
// This layer describes the fuse map, the wiring and the pins, and converts a
// programmed device between its fields and its fuses. It chooses no
// placement and no route.

enum class Mach5Family : std::uint8_t
{
    M5,
    M5A,
    M5LV
};

// Control product terms of a block, in row order: two output enables, three
// set/reset lines (RI2 is also the latch enable) and the four terms of the
// clock generator. CK0 is clock line 0 or enables it; CK1 enables the rising
// and CK2 the falling edge of line 1; CK3 is line 3 or enables lines 2 and 3.
enum class Mach5Control : std::uint8_t
{
    OE0,
    OE1,
    RI0,
    RI1,
    RI2,
    CK0,
    CK1,
    CK2,
    CK3
};

// Power of a block. The electrical fuses hold it as a two-bit code.
enum class Mach5Power : std::uint8_t
{
    Low,
    MediumLow,
    MediumHigh,
    High
};

// The fields that share the main fuses. Every fuse belongs to exactly one.
enum class Mach5Field : std::uint8_t
{
    Level1Select,    // block, array input, bit 0..2
    Level1Spare,     // block, array input: unused fuse beside select bit 2
    Level2Select,    // block, source element, bit 0..1
    ControlTerm,     // block, control term, column 0..63
    ClusterTerm,     // block, 4 * cluster + term, column 0..63
    MacrocellWord,   // block, macrocell, bit 0..11
    BlockWord,       // block, 0, bit 0..12
    ClockSelect,     // 0, clock pin, bit 0..1
    Level3Select,    // segment, segment-interconnect line, bit 0..1
    Level3Direction  // segment, segment-interconnect line, 0
};

struct Mach5Fuse
{
    Mach5Field field;
    unsigned block;  // or segment, for the level-3 fields
    unsigned index;
    unsigned bit;
};

// The 12 fuses of a macrocell word as fields, in fuse order. A field of
// several fuses holds its lowest bit first. The defaults are the fuses at 1.
struct Mach5MacrocellWord
{
    static constexpr unsigned bits = 12;
    // Fuse 0. 0: term 0 of the cluster with this macrocell's number is the
    // second input of the macrocell's XOR gate, wherever the rest of that
    // cluster is steered. 1: it is an OR term like the other three.
    std::uint8_t xor_term = 1;
    // Fuse 1. 1: inverted.
    std::uint8_t polarity = 1;
    // Fuses 2-4. They steer the cluster with this macrocell's number: the
    // target macrocell modulo 8.
    std::uint8_t steer = 7;
    // Fuses 5-6: block clock line 0..3.
    std::uint8_t clock = 3;
    // Fuses 7-8: 0 always enabled, 1 OE0, 2 OE1, 3 disabled.
    std::uint8_t output_enable = 3;
    // Fuses 9-10: set/reset line RI0..RI2 of a register. 3: no register;
    // `preset` then tells a latch (0, enabled by RI2) from a combinatorial
    // macrocell (1).
    std::uint8_t set_reset = 3;
    // Fuse 11. Register: 0 reset, 1 preset.
    std::uint8_t preset = 1;
};

// The 13 fuses of a block word as fields, in fuse order.
struct Mach5BlockWord
{
    static constexpr unsigned bits = 13;
    // Fuses 0-1: one for each of the two input muxes of a block; 1 when
    // unused.
    std::array<std::uint8_t, 2> input_mux{1, 1};
    // Fuses 2-7: the clock pin 0..3 behind clock line 0, behind line 1 and
    // behind lines 2 and 3. Each has two fuses, which hold 3 minus the
    // number of the pin.
    std::array<std::uint8_t, 3> pin_clock{0, 0, 0};
    // Fuse 8. 1: clock line 0 is its pin clock, enabled by CK0. 0: it is
    // the term CK0 itself.
    std::uint8_t clock0_enable = 1;
    // Fuse 9. 1: rising edge, true term.
    std::uint8_t clock0_polarity = 1;
    // Fuse 10. 1: clock line 3 is the complement of line 2, and CK3 enables
    // both. 0: line 3 is the term CK3.
    std::uint8_t clock23_mode = 1;
    // Fuses 11 and 12. 1: true term.
    std::uint8_t ri1_polarity = 1;
    std::uint8_t ri2_polarity = 1;
};

enum class Mach5PinKind : std::uint8_t
{
    Unconnected,
    Ground,
    Supply,
    Io,
    Clock,
    Jtag
};

struct Mach5Pin
{
    Mach5PinKind kind = Mach5PinKind::Unconnected;
    unsigned block    = 0;  // Io
    unsigned pad      = 0;  // Io: the pad, which is also its macrocell
    unsigned clock    = 0;  // Clock: 0..3
};

// One die in one package.
struct Mach5DeviceLayout
{
    static constexpr unsigned blocks_per_segment = 4;
    static constexpr unsigned cells_per_block    = 16;  // macrocells, I/O pads, clusters
    static constexpr unsigned terms_per_cluster  = 4;
    static constexpr unsigned inputs_per_block   = 32;  // array inputs, one level-1 mux each
    // Level-2 source elements of a block: the feedbacks of macrocells 0-15,
    // then the pins of pads 0-15.
    static constexpr unsigned elements_per_block = 32;
    static constexpr unsigned segment_lines      = 128;  // block-interconnect lines of a segment
    static constexpr unsigned level1_choices     = 7;
    static constexpr unsigned level2_choices     = 3;
    static constexpr unsigned level3_choices     = 3;
    static constexpr unsigned clock_choices      = 3;
    // Select value of a level-1 mux for its local source: the feedback of
    // macrocell n for array input n < 16, the pin of pad n - 16 otherwise.
    static constexpr unsigned level1_local = 7;
    // Select value of the other switches for no connection.
    static constexpr unsigned unconnected = 3;

    // A block is 76 rows of 64 fuses, 16 macrocell words and a block word.
    // Rows 0 and 1 hold the level-1 selects, row 2 the level-2 selects.
    // Rows 3-11 are the control terms, rows 12-75 the clusters. A term has
    // two columns for each array input.
    static constexpr unsigned row_width         = 64;
    static constexpr unsigned first_control_row = 3;
    static constexpr unsigned control_terms     = 9;
    static constexpr unsigned first_cluster_row = 12;
    static constexpr unsigned rows              = 76;
    static constexpr unsigned block_fuses       = rows * row_width + cells_per_block * 12 + 13;

    std::string device;  // die and package, such as MACH256208
    unsigned macrocells = 0;
    unsigned segments   = 0;
    unsigned lines      = 0;  // segment-interconnect lines of the die
    unsigned pins       = 0;
    bool ball_grid      = false;  // pins are named by ball

    // Pin of each I/O pad, [16 * block + pad]; 0 when the package does not
    // bond the pad out.
    std::vector<std::uint16_t> pad_pins;
    std::array<unsigned, 4> clock_pins{};  // CLOCK0..CLOCK3
    std::array<unsigned, 4> jtag_pins{};   // in pin order
    std::vector<unsigned> ground_pins, supply_pins;

    // Switch matrices: block-interconnect lines, [index][select].
    // level1_lines: [32 * block of the segment + array input], 7 selects.
    // level2_lines: [32 * block of the segment + element], 3 selects.
    // level3_lines: [lines * segment + segment-interconnect line], 3 selects.
    // clock_lines: [clock pin], 3 selects, in segment clock_segments[pin].
    std::vector<std::uint8_t> level1_lines, level2_lines, level3_lines, clock_lines;
    std::array<unsigned, 4> clock_segments{};

    unsigned blocks() const { return blocks_per_segment * segments; }
    std::size_t fuse_count() const;

    // Main fuses of a block. Blocks count through the segments: block
    // 4 * segment + n is block A + n of that segment.
    std::size_t block_address(unsigned block) const;
    std::size_t level1_address(unsigned block, unsigned input, unsigned bit) const;
    std::size_t level1_spare_address(unsigned block, unsigned input) const;
    std::size_t level2_address(unsigned block, unsigned element, unsigned bit) const;
    static unsigned control_row(Mach5Control term) { return first_control_row + static_cast<unsigned>(term); }
    static unsigned cluster_row(unsigned cluster, unsigned term);
    // Fuse of a control or cluster term. A fuse at 0 connects its literal;
    // a term with both literals of one array input is constant 0.
    std::size_t term_address(unsigned block, unsigned row, unsigned column) const;
    std::size_t literal_address(unsigned block, unsigned row, unsigned input, bool complement) const;
    // First fuse of the macrocell word and of the block word.
    std::size_t macrocell_address(unsigned block, unsigned cell) const;
    std::size_t block_word_address(unsigned block) const;

    // Main fuses behind the blocks: a two-bit select for each clock pin
    // that enters the array as a signal, then the level-3 selects of every
    // segment, then one direction fuse for each segment and
    // segment-interconnect line (0: the segment drives the line, 1: it
    // listens).
    std::size_t clock_select_address(unsigned clock, unsigned bit) const;
    std::size_t level3_select_address(unsigned segment, unsigned line, unsigned bit) const;
    std::size_t level3_direction_address(unsigned segment, unsigned line) const;

    // The field a main fuse belongs to.
    Mach5Fuse fuse(std::size_t address) const;

    // Electrical fuses. For each block, the last one first: two power bits,
    // then the slew bits of macrocells 15 down to 0 (1: fast). Then the
    // turbo bit and, on M5A parts only, the pull-up bit.
    unsigned electrical_count(Mach5Family family) const;
    std::size_t power_address(unsigned block, unsigned bit) const;
    std::size_t slew_address(unsigned block, unsigned cell) const;
    std::size_t turbo_address() const;
    std::size_t pull_up_address() const;

    // Block-interconnect line behind a select value of each switch.
    unsigned level1_line(unsigned block, unsigned input, unsigned choice) const;
    unsigned level2_line(unsigned block, unsigned element, unsigned choice) const;
    unsigned level3_line(unsigned segment, unsigned line, unsigned choice) const;
    unsigned clock_line(unsigned clock, unsigned choice) const;

    // Pin of a pad, or 0 when the package does not bond it out.
    unsigned pad_pin(unsigned block, unsigned pad) const;
    Mach5Pin pin(unsigned number) const;
    // Pins are numbered from 1. An array package names them by ball.
    std::string pin_name(unsigned number) const;
    unsigned pin_number(const std::string& name) const;  // 0: no such pin
};

// The clusters that macrocell `cell` of a block can take: its own, three
// below and four above it for macrocells 0-3 and 8-11, four below and three
// above it for the others, as far as the block has them.
struct Mach5ClusterRange
{
    unsigned first, last;
};
Mach5ClusterRange mach5_steering_clusters(unsigned cell);
// The macrocell that `cluster` feeds when its steer field holds `value`,
// or -1 when no macrocell in its reach has that number modulo 8.
int mach5_steering_target(unsigned cluster, unsigned value);

// The two power fuses of a block as a number, the first fuse lowest: 0 low,
// 1 medium low, 2 medium high, 3 high. M5 parts on the dies with fewer than
// five segments (128, 192 and 256 macrocells) exchange the codes of the two
// middle levels. The larger M5 dies and all M5A and M5LV parts do not.
unsigned mach5_power_code(const Mach5DeviceLayout& layout, Mach5Family family, Mach5Power power);

std::vector<std::string> mach5_device_names();
const Mach5DeviceLayout& mach5_device_layout(const std::string& device);

// A part type in one package.
struct Mach5Part
{
    Mach5Family family;
    std::string type;     // such as M5-256/160
    char package_letter;  // as in the ordering part number
    std::string package;  // such as 208PQFP
    std::string device;   // name of its Mach5DeviceLayout
};
const std::vector<Mach5Part>& mach5_parts();
// Null when the part list has no such part.
const Mach5Part* mach5_find_part(const std::string& type, char package_letter);
// By ordering part number, such as M5-256/160-7YC: part type, speed,
// package letter and temperature grade. Speed and grade are not checked,
// and the speed can be left out.
const Mach5Part* mach5_find_part(const std::string& number);

// The part that a design names as its device, with the ordering part number
// that its JEDEC file carries.
struct Mach5Selection
{
    const Mach5Part* part = nullptr;  // null: not a MACH 5 part
    std::string number;
};
// `name` is an ordering part number, or a device name with the family as a
// suffix: MACH128100 is the M5 part in that package, MACH128100A the M5A
// part and MACH128100LV the M5LV part. A device name does not tell the
// speed, so the part number of such a selection has none: M5-128/68-YC.
// Letter case is ignored.
Mach5Selection mach5_select(const std::string& name);

// A programmed device, field by field. Every main and electrical fuse
// belongs to exactly one field, so encode_mach5() and decode_mach5() convert
// between the two forms without loss. A field holds the value of its fuses,
// the lowest bit first, unless noted.
struct Mach5Physical
{
    // One array input in a product term: its two fuses, the one of the true
    // literal lowest. A fuse at 0 connects its literal.
    enum class Literal : std::uint8_t
    {
        Contradiction = 0,  // both literals: the term is constant 0
        Negative      = 1,  // the complement of the input
        Positive      = 2,  // the input
        DontCare      = 3   // the input is not in the term
    };
    using Term = std::array<Literal, Mach5DeviceLayout::inputs_per_block>;

    struct Block
    {
        // Every main fuse 1 and every electrical fuse 0.
        Block();
        // Select of each array input's level-1 mux: 0-6 a line of the
        // segment, 7 the local source.
        std::array<std::uint8_t, Mach5DeviceLayout::inputs_per_block> level1_selects;
        // The unused fuse beside each level-1 select.
        std::array<std::uint8_t, Mach5DeviceLayout::inputs_per_block> level1_spares;
        // Select of each source element's level-2 switch: 0-2 a line of the
        // segment, 3 none.
        std::array<std::uint8_t, Mach5DeviceLayout::elements_per_block> level2_selects;
        std::array<Term, Mach5DeviceLayout::control_terms> control_terms;  // by Mach5Control
        // [4 * cluster + term]
        std::array<Term, Mach5DeviceLayout::cells_per_block * Mach5DeviceLayout::terms_per_cluster> cluster_terms;
        std::array<Mach5MacrocellWord, Mach5DeviceLayout::cells_per_block> macrocells;
        Mach5BlockWord word;
        // Electrical fuses.
        Mach5Power power = Mach5Power::Low;
        std::array<std::uint8_t, Mach5DeviceLayout::cells_per_block> fast_slew{};  // by macrocell
    };
    std::vector<Block> blocks;
    // Select of each clock pin that enters the array as a signal: 0-2 a line
    // of its segment, 3 none.
    std::array<std::uint8_t, 4> clock_selects{3, 3, 3, 3};
    // Level 3, [lines * segment + segment-interconnect line]. Select: 0-2 a
    // line of the segment, 3 none. Direction: 0 the segment drives the
    // segment-interconnect line, 1 it listens.
    std::vector<std::uint8_t> level3_selects, level3_listens;
    // Electrical fuses.
    std::uint8_t turbo   = 0;
    std::uint8_t pull_up = 0;  // M5A only
};
// A device with every main fuse at 1 and every electrical fuse at 0.
Mach5Physical empty_mach5(const Mach5DeviceLayout& layout);

// The image names the device of the layout. Its JEDEC form also needs the
// ordering part number in FuseImage::device_label.
FuseImage encode_mach5(const Mach5DeviceLayout& layout, Mach5Family family, const Mach5Physical& physical,
                       const std::string& design = {});
Mach5Physical decode_mach5(const Mach5DeviceLayout& layout, Mach5Family family, const FuseImage& image);

}  // namespace machxl
