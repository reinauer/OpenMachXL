#include "device_mach5.hpp"

#include <algorithm>
#include <cctype>
#include <stdexcept>
#include <utility>

namespace machxl {
namespace {
constexpr unsigned macrocell_offset  = Mach5DeviceLayout::rows * Mach5DeviceLayout::row_width;
constexpr unsigned block_word_offset = macrocell_offset + Mach5DeviceLayout::cells_per_block * Mach5MacrocellWord::bits;
constexpr unsigned clock_select_fuses = 8;
// Electrical fuses of a block: two power bits and 16 slew bits.
constexpr unsigned block_electrical = 2 + Mach5DeviceLayout::cells_per_block;
// An array package has balls on the outer four rings of a square grid.
constexpr unsigned ball_rings = 4;
// Row letters of the ball names; rows past the last letter are AA, AB, ...
const char ball_rows[] = "ABCDEFGHJKLMNPRTUVWY";

static_assert(block_word_offset + Mach5BlockWord::bits == Mach5DeviceLayout::block_fuses, "block size");

void require(bool condition, const char* message)
{
    if (!condition)
        throw std::invalid_argument(message);
}

struct Die
{
    unsigned macrocells, segments, lines;
    std::vector<unsigned> clock_segments;
    std::vector<std::uint8_t> clock_lines, level3_lines;
};
struct Tables
{
    std::vector<std::uint8_t> level1_lines, level2_lines;
    std::vector<Die> dies;
};
struct Package
{
    const char* device;
    unsigned macrocells, pins;
    bool ball_grid;
    std::vector<std::uint16_t> pad_pins;
    std::vector<unsigned> clock_pins, jtag_pins, ground_pins, supply_pins;
};

const std::vector<Mach5DeviceLayout>& layouts()
{
    static const std::vector<Mach5DeviceLayout> data = [] {
        static const Tables tables = {
#include "device_mach5_tables.inc"
        };
        static const Package packages[] = {
#include "device_mach5_packages.inc"
        };
        require(tables.level1_lines.size() == Mach5DeviceLayout::blocks_per_segment *
                                                  Mach5DeviceLayout::inputs_per_block *
                                                  Mach5DeviceLayout::level1_choices &&
                    tables.level2_lines.size() == Mach5DeviceLayout::blocks_per_segment *
                                                      Mach5DeviceLayout::elements_per_block *
                                                      Mach5DeviceLayout::level2_choices,
                "MACH 5 level-1 or level-2 table has the wrong size");
        std::vector<Mach5DeviceLayout> result;
        for (const auto& package : packages) {
            const auto die = std::find_if(tables.dies.begin(), tables.dies.end(),
                                          [&](const Die& d) { return d.macrocells == package.macrocells; });
            if (die == tables.dies.end())
                throw std::invalid_argument("MACH 5 package names an unknown die");
            Mach5DeviceLayout layout;
            layout.device       = package.device;
            layout.macrocells   = die->macrocells;
            layout.segments     = die->segments;
            layout.lines        = die->lines;
            layout.pins         = package.pins;
            layout.ball_grid    = package.ball_grid;
            layout.pad_pins     = package.pad_pins;
            layout.ground_pins  = package.ground_pins;
            layout.supply_pins  = package.supply_pins;
            layout.level1_lines = tables.level1_lines;
            layout.level2_lines = tables.level2_lines;
            layout.level3_lines = die->level3_lines;
            layout.clock_lines  = die->clock_lines;
            // The level-3 selects of a segment lie in four groups.
            require(
                layout.macrocells == layout.blocks() * Mach5DeviceLayout::cells_per_block && layout.lines % 4 == 0 &&
                    layout.level3_lines.size() == layout.segments * layout.lines * Mach5DeviceLayout::level3_choices &&
                    layout.clock_lines.size() == 4 * Mach5DeviceLayout::clock_choices &&
                    die->clock_segments.size() == 4,
                "MACH 5 die table has the wrong size");
            require(layout.pad_pins.size() == layout.macrocells && package.clock_pins.size() == 4 &&
                        package.jtag_pins.size() == 4,
                    "MACH 5 package table has the wrong size");
            for (unsigned n = 0; n < 4; ++n) {
                layout.clock_pins[n]     = package.clock_pins[n];
                layout.jtag_pins[n]      = package.jtag_pins[n];
                layout.clock_segments[n] = die->clock_segments[n];
            }
            result.push_back(std::move(layout));
        }
        return result;
    }();
    return data;
}

// Rows and columns of the ball grid of an array package.
unsigned grid_size(unsigned pins)
{
    return (pins + 4 * ball_rings * ball_rings) / (4 * ball_rings);
}

// Ball names in pin order: column by column from the highest number down,
// rows from A up.
std::vector<std::string> ball_names(unsigned pins)
{
    const unsigned size    = grid_size(pins);
    const unsigned letters = sizeof ball_rows - 1;
    const auto on_ring     = [&](unsigned index) { return index < ball_rings || index >= size - ball_rings; };
    std::vector<std::string> names;
    for (unsigned column = size; column > 0; --column)
        for (unsigned row = 0; row < size; ++row)
            if (on_ring(row) || on_ring(column - 1)) {
                std::string name;
                if (row >= letters)
                    name += ball_rows[row / letters - 1];
                name += ball_rows[row % letters];
                names.push_back(name + std::to_string(column));
            }
    return names;
}

// The fields of a word lie at successive fuses. FuseWriter and FuseReader
// walk them in the same order, so one list of fields serves both directions.
struct FuseWriter
{
    std::vector<std::uint8_t>& fuses;
    std::size_t address;
    void field(std::uint8_t value, unsigned width)
    {
        require(value < (1u << width), "MACH 5 field out of range");
        for (unsigned bit = 0; bit < width; ++bit)
            fuses[address++] = value >> bit & 1;
    }
    // A field whose fuses hold `top` minus the value.
    void complement(std::uint8_t value, unsigned width, unsigned top)
    {
        require(value <= top, "MACH 5 field out of range");
        field(std::uint8_t(top - value), width);
    }
};
struct FuseReader
{
    const std::vector<std::uint8_t>& fuses;
    std::size_t address;
    void field(std::uint8_t& value, unsigned width)
    {
        value = 0;
        for (unsigned bit = 0; bit < width; ++bit)
            value |= std::uint8_t(fuses[address++] << bit);
    }
    void complement(std::uint8_t& value, unsigned width, unsigned top)
    {
        field(value, width);
        value = std::uint8_t(top - value);
    }
};

template <class Fuses, class Word>
void macrocell_word(Fuses& fuses, Word& word)
{
    fuses.field(word.xor_term, 1);
    fuses.field(word.polarity, 1);
    fuses.field(word.steer, 3);
    fuses.field(word.clock, 2);
    fuses.field(word.output_enable, 2);
    fuses.field(word.set_reset, 2);
    fuses.field(word.preset, 1);
}

template <class Fuses, class Word>
void block_word(Fuses& fuses, Word& word)
{
    for (auto& mux : word.input_mux)
        fuses.field(mux, 1);
    for (auto& pin : word.pin_clock)
        fuses.complement(pin, 2, 3);
    fuses.field(word.clock0_enable, 1);
    fuses.field(word.clock0_polarity, 1);
    fuses.field(word.clock23_mode, 1);
    fuses.field(word.ri1_polarity, 1);
    fuses.field(word.ri2_polarity, 1);
}

void require_dimensions(const Mach5DeviceLayout& layout, const Mach5Physical& physical)
{
    const std::size_t level3 = std::size_t(layout.segments) * layout.lines;
    require(physical.blocks.size() == layout.blocks() && physical.level3_selects.size() == level3 &&
                physical.level3_listens.size() == level3,
            "MACH 5 image differs from the device dimensions");
}
}  // namespace

std::size_t Mach5DeviceLayout::fuse_count() const
{
    return std::size_t(blocks()) * block_fuses + clock_select_fuses + std::size_t(3) * segments * lines;
}

std::size_t Mach5DeviceLayout::block_address(unsigned block) const
{
    require(block < blocks(), "MACH 5 block out of range");
    return std::size_t(block) * block_fuses;
}

// Select bits 0 and 1 of array input n are columns 2n and 2n + 1 of row 0.
// Bit 2 is column 2n of row 1; column 2n + 1 of that row is unused.
std::size_t Mach5DeviceLayout::level1_address(unsigned block, unsigned input, unsigned bit) const
{
    require(input < inputs_per_block && bit < 3, "MACH 5 level-1 select out of range");
    return block_address(block) + (bit < 2 ? 2 * input + bit : row_width + 2 * input);
}

std::size_t Mach5DeviceLayout::level1_spare_address(unsigned block, unsigned input) const
{
    require(input < inputs_per_block, "MACH 5 array input out of range");
    return block_address(block) + row_width + 2 * input + 1;
}

std::size_t Mach5DeviceLayout::level2_address(unsigned block, unsigned element, unsigned bit) const
{
    require(element < elements_per_block && bit < 2, "MACH 5 level-2 select out of range");
    return block_address(block) + 2 * row_width + 2 * element + bit;
}

unsigned Mach5DeviceLayout::cluster_row(unsigned cluster, unsigned term)
{
    require(cluster < cells_per_block && term < terms_per_cluster, "MACH 5 cluster term out of range");
    return first_cluster_row + terms_per_cluster * cluster + term;
}

std::size_t Mach5DeviceLayout::term_address(unsigned block, unsigned row, unsigned column) const
{
    require(row >= first_control_row && row < rows && column < row_width, "MACH 5 term fuse out of range");
    return block_address(block) + row * row_width + column;
}

// Array input n has its true literal in column 2n and its complement in
// column 2n + 1.
std::size_t Mach5DeviceLayout::literal_address(unsigned block, unsigned row, unsigned input, bool complement) const
{
    require(input < inputs_per_block, "MACH 5 array input out of range");
    return term_address(block, row, 2 * input + (complement ? 1 : 0));
}

std::size_t Mach5DeviceLayout::macrocell_address(unsigned block, unsigned cell) const
{
    require(cell < cells_per_block, "MACH 5 macrocell out of range");
    return block_address(block) + macrocell_offset + cell * Mach5MacrocellWord::bits;
}

std::size_t Mach5DeviceLayout::block_word_address(unsigned block) const
{
    return block_address(block) + block_word_offset;
}

std::size_t Mach5DeviceLayout::clock_select_address(unsigned clock, unsigned bit) const
{
    require(clock < 4 && bit < 2, "MACH 5 clock select out of range");
    return std::size_t(blocks()) * block_fuses + 2 * clock + bit;
}

// The selects of a segment lie in four groups of a quarter of the lines:
// bit 0 of every line of the group, then bit 1 of every line of the group.
std::size_t Mach5DeviceLayout::level3_select_address(unsigned segment, unsigned line, unsigned bit) const
{
    require(segment < segments && line < lines && bit < 2, "MACH 5 level-3 select out of range");
    const unsigned group = lines / 4;
    return std::size_t(blocks()) * block_fuses + clock_select_fuses + std::size_t(segment) * 2 * lines +
           (line / group) * 2 * group + bit * group + line % group;
}

std::size_t Mach5DeviceLayout::level3_direction_address(unsigned segment, unsigned line) const
{
    require(segment < segments && line < lines, "MACH 5 level-3 line out of range");
    return std::size_t(blocks()) * block_fuses + clock_select_fuses + std::size_t(2) * segments * lines +
           std::size_t(segment) * lines + line;
}

Mach5Fuse Mach5DeviceLayout::fuse(std::size_t address) const
{
    require(address < fuse_count(), "MACH 5 fuse out of range");
    const std::size_t block_end = std::size_t(blocks()) * block_fuses;
    if (address < block_end) {
        const unsigned block  = unsigned(address / block_fuses);
        const unsigned offset = unsigned(address % block_fuses);
        const unsigned row = offset / row_width, column = offset % row_width;
        if (offset >= block_word_offset)
            return {Mach5Field::BlockWord, block, 0, offset - block_word_offset};
        if (offset >= macrocell_offset)
            return {Mach5Field::MacrocellWord, block, (offset - macrocell_offset) / Mach5MacrocellWord::bits,
                    (offset - macrocell_offset) % Mach5MacrocellWord::bits};
        if (row >= first_cluster_row)
            return {Mach5Field::ClusterTerm, block, row - first_cluster_row, column};
        if (row >= first_control_row)
            return {Mach5Field::ControlTerm, block, row - first_control_row, column};
        if (row == 2)
            return {Mach5Field::Level2Select, block, column / 2, column % 2};
        if (row == 0)
            return {Mach5Field::Level1Select, block, column / 2, column % 2};
        if (column % 2)
            return {Mach5Field::Level1Spare, block, column / 2, 0};
        return {Mach5Field::Level1Select, block, column / 2, 2};
    }
    std::size_t offset = address - block_end;
    if (offset < clock_select_fuses)
        return {Mach5Field::ClockSelect, 0, unsigned(offset / 2), unsigned(offset % 2)};
    offset -= clock_select_fuses;
    const std::size_t selects = std::size_t(2) * segments * lines;
    if (offset < selects) {
        const unsigned group = lines / 4;
        const unsigned place = unsigned(offset % (2 * lines));
        return {Mach5Field::Level3Select, unsigned(offset / (2 * lines)), place / (2 * group) * group + place % group,
                place % (2 * group) / group};
    }
    offset -= selects;
    return {Mach5Field::Level3Direction, unsigned(offset / lines), unsigned(offset % lines), 0};
}

unsigned Mach5DeviceLayout::electrical_count(Mach5Family family) const
{
    return blocks() * block_electrical + 1 + (family == Mach5Family::M5A ? 1 : 0);
}

std::size_t Mach5DeviceLayout::power_address(unsigned block, unsigned bit) const
{
    require(block < blocks() && bit < 2, "MACH 5 power bit out of range");
    return std::size_t(blocks() - 1 - block) * block_electrical + bit;
}

std::size_t Mach5DeviceLayout::slew_address(unsigned block, unsigned cell) const
{
    require(block < blocks() && cell < cells_per_block, "MACH 5 slew bit out of range");
    return std::size_t(blocks() - 1 - block) * block_electrical + 2 + (cells_per_block - 1 - cell);
}

std::size_t Mach5DeviceLayout::turbo_address() const
{
    return std::size_t(blocks()) * block_electrical;
}

std::size_t Mach5DeviceLayout::pull_up_address() const
{
    return turbo_address() + 1;
}

unsigned Mach5DeviceLayout::level1_line(unsigned block, unsigned input, unsigned choice) const
{
    require(block < blocks() && input < inputs_per_block && choice < level1_choices,
            "MACH 5 level-1 choice out of range");
    return level1_lines[((block % blocks_per_segment) * inputs_per_block + input) * level1_choices + choice];
}

unsigned Mach5DeviceLayout::level2_line(unsigned block, unsigned element, unsigned choice) const
{
    require(block < blocks() && element < elements_per_block && choice < level2_choices,
            "MACH 5 level-2 choice out of range");
    return level2_lines[((block % blocks_per_segment) * elements_per_block + element) * level2_choices + choice];
}

unsigned Mach5DeviceLayout::level3_line(unsigned segment, unsigned line, unsigned choice) const
{
    require(segment < segments && line < lines && choice < level3_choices, "MACH 5 level-3 choice out of range");
    return level3_lines[(std::size_t(segment) * lines + line) * level3_choices + choice];
}

unsigned Mach5DeviceLayout::clock_line(unsigned clock, unsigned choice) const
{
    require(clock < 4 && choice < clock_choices, "MACH 5 clock choice out of range");
    return clock_lines[clock * clock_choices + choice];
}

unsigned Mach5DeviceLayout::pad_pin(unsigned block, unsigned pad) const
{
    require(block < blocks() && pad < cells_per_block, "MACH 5 pad out of range");
    return pad_pins[block * cells_per_block + pad];
}

Mach5Pin Mach5DeviceLayout::pin(unsigned number) const
{
    require(number >= 1 && number <= pins, "MACH 5 pin out of range");
    Mach5Pin result;
    const auto pad = std::find(pad_pins.begin(), pad_pins.end(), number);
    const auto has = [&](const auto& list) { return std::find(list.begin(), list.end(), number) != list.end(); };
    if (pad != pad_pins.end()) {
        const auto index = unsigned(pad - pad_pins.begin());
        result.kind      = Mach5PinKind::Io;
        result.block     = index / cells_per_block;
        result.pad       = index % cells_per_block;
    } else if (has(clock_pins)) {
        result.kind  = Mach5PinKind::Clock;
        result.clock = unsigned(std::find(clock_pins.begin(), clock_pins.end(), number) - clock_pins.begin());
    } else if (has(jtag_pins)) {
        result.kind = Mach5PinKind::Jtag;
    } else if (has(ground_pins)) {
        result.kind = Mach5PinKind::Ground;
    } else if (has(supply_pins)) {
        result.kind = Mach5PinKind::Supply;
    }
    return result;
}

std::string Mach5DeviceLayout::pin_name(unsigned number) const
{
    require(number >= 1 && number <= pins, "MACH 5 pin out of range");
    return ball_grid ? ball_names(pins)[number - 1] : std::to_string(number);
}

unsigned Mach5DeviceLayout::pin_number(const std::string& name) const
{
    if (ball_grid) {
        const auto names = ball_names(pins);
        const auto found = std::find(names.begin(), names.end(), name);
        return found == names.end() ? 0 : unsigned(found - names.begin()) + 1;
    }
    for (unsigned number = 1; number <= pins; ++number)
        if (std::to_string(number) == name)
            return number;
    return 0;
}

Mach5ClusterRange mach5_steering_clusters(unsigned cell)
{
    require(cell < Mach5DeviceLayout::cells_per_block, "MACH 5 macrocell out of range");
    const int below = cell % 8 < 4 ? 3 : 4;
    const int first = int(cell) - below, last = first + 7;
    return {unsigned(std::max(first, 0)), unsigned(std::min(last, int(Mach5DeviceLayout::cells_per_block) - 1))};
}

int mach5_steering_target(unsigned cluster, unsigned value)
{
    require(cluster < Mach5DeviceLayout::cells_per_block && value < 8, "MACH 5 cluster steering out of range");
    for (unsigned cell = value; cell < Mach5DeviceLayout::cells_per_block; cell += 8) {
        const auto range = mach5_steering_clusters(cell);
        if (cluster >= range.first && cluster <= range.last)
            return int(cell);
    }
    return -1;
}

unsigned mach5_power_code(const Mach5DeviceLayout& layout, Mach5Family family, Mach5Power power)
{
    const bool exchanged = family == Mach5Family::M5 && layout.segments < 5;
    switch (power) {
    case Mach5Power::Low:
        return 0;
    case Mach5Power::MediumLow:
        return exchanged ? 2 : 1;
    case Mach5Power::MediumHigh:
        return exchanged ? 1 : 2;
    case Mach5Power::High:
        return 3;
    }
    throw std::invalid_argument("MACH 5 power level out of range");
}

std::vector<std::string> mach5_device_names()
{
    std::vector<std::string> names;
    for (const auto& layout : layouts())
        names.push_back(layout.device);
    return names;
}

const Mach5DeviceLayout& mach5_device_layout(const std::string& device)
{
    for (const auto& layout : layouts())
        if (layout.device == device)
            return layout;
    throw std::invalid_argument("unknown MACH 5 device " + device);
}

const std::vector<Mach5Part>& mach5_parts()
{
    static const std::vector<Mach5Part> parts = {
#include "device_mach5_parts.inc"
    };
    return parts;
}

const Mach5Part* mach5_find_part(const std::string& type, char package_letter)
{
    for (const auto& part : mach5_parts())
        if (part.type == type && part.package_letter == package_letter)
            return &part;
    return nullptr;
}

const Mach5Part* mach5_find_part(const std::string& number)
{
    // TYPE-<speed><package letter><grade>
    const auto dash = number.rfind('-');
    if (dash == std::string::npos || number.size() < dash + 3)
        return nullptr;
    const auto digit = [](char c) { return c >= '0' && c <= '9'; };
    const auto grade = number.back();
    if (!std::all_of(number.begin() + dash + 1, number.end() - 2, digit) || (grade != 'C' && grade != 'I'))
        return nullptr;
    return mach5_find_part(number.substr(0, dash), number[number.size() - 2]);
}

Mach5Selection mach5_select(const std::string& name)
{
    std::string text = name;
    for (auto& c : text)
        c = char(std::toupper(static_cast<unsigned char>(c)));
    if (const auto* part = mach5_find_part(text))
        return {part, std::move(text)};
    // MACH<macrocells><package> with A or LV for the family.
    auto family = Mach5Family::M5;
    auto device = std::move(text);
    if (device.size() > 2 && device.compare(device.size() - 2, 2, "LV") == 0) {
        family = Mach5Family::M5LV;
        device.resize(device.size() - 2);
    } else if (!device.empty() && device.back() == 'A') {
        family = Mach5Family::M5A;
        device.pop_back();
    }
    for (const auto& part : mach5_parts())
        if (part.family == family && part.device == device)
            return {&part, part.type + "-" + part.package_letter + "C"};
    return {};
}

Mach5Physical::Block::Block()
{
    Term blank;
    blank.fill(Literal::DontCare);
    level1_selects.fill(Mach5DeviceLayout::level1_local);
    level1_spares.fill(1);
    level2_selects.fill(Mach5DeviceLayout::unconnected);
    control_terms.fill(blank);
    cluster_terms.fill(blank);
}

Mach5Physical empty_mach5(const Mach5DeviceLayout& layout)
{
    Mach5Physical physical;
    physical.blocks.resize(layout.blocks());
    physical.level3_selects.assign(std::size_t(layout.segments) * layout.lines, Mach5DeviceLayout::unconnected);
    physical.level3_listens.assign(std::size_t(layout.segments) * layout.lines, 1);
    return physical;
}

FuseImage encode_mach5(const Mach5DeviceLayout& layout, Mach5Family family, const Mach5Physical& physical,
                       const std::string& design)
{
    require_dimensions(layout, physical);
    require(physical.turbo < 2 && physical.pull_up < 2, "MACH 5 electrical fuse out of range");
    require(family == Mach5Family::M5A || !physical.pull_up, "Only M5A parts have a pull-up fuse");
    FuseImage image;
    image.layout    = JedecLayout::Mach5;
    image.device    = layout.device;
    image.design    = design;
    image.pin_count = layout.pins;
    image.fuses.resize(layout.fuse_count());
    image.electrical.resize(layout.electrical_count(family));
    auto& fuses = image.fuses;
    for (unsigned b = 0; b < layout.blocks(); ++b) {
        const auto& block = physical.blocks[b];
        for (unsigned input = 0; input < Mach5DeviceLayout::inputs_per_block; ++input) {
            const unsigned select = block.level1_selects[input];
            require(select < 8 && block.level1_spares[input] < 2, "MACH 5 level-1 select out of range");
            for (unsigned bit = 0; bit < 3; ++bit)
                fuses[layout.level1_address(b, input, bit)] = select >> bit & 1;
            fuses[layout.level1_spare_address(b, input)] = block.level1_spares[input];
        }
        for (unsigned element = 0; element < Mach5DeviceLayout::elements_per_block; ++element) {
            const unsigned select = block.level2_selects[element];
            require(select < 4, "MACH 5 level-2 select out of range");
            for (unsigned bit = 0; bit < 2; ++bit)
                fuses[layout.level2_address(b, element, bit)] = select >> bit & 1;
        }
        const auto put_term = [&](unsigned row, const Mach5Physical::Term& term) {
            for (unsigned input = 0; input < Mach5DeviceLayout::inputs_per_block; ++input) {
                const auto literal = static_cast<unsigned>(term[input]);
                require(literal < 4, "MACH 5 product literal out of range");
                fuses[layout.literal_address(b, row, input, false)] = literal & 1;
                fuses[layout.literal_address(b, row, input, true)]  = literal >> 1;
            }
        };
        for (unsigned term = 0; term < block.control_terms.size(); ++term)
            put_term(Mach5DeviceLayout::first_control_row + term, block.control_terms[term]);
        for (unsigned term = 0; term < block.cluster_terms.size(); ++term)
            put_term(Mach5DeviceLayout::first_cluster_row + term, block.cluster_terms[term]);
        for (unsigned cell = 0; cell < Mach5DeviceLayout::cells_per_block; ++cell) {
            FuseWriter writer{fuses, layout.macrocell_address(b, cell)};
            macrocell_word(writer, block.macrocells[cell]);
            require(block.fast_slew[cell] < 2, "MACH 5 electrical fuse out of range");
            image.electrical[layout.slew_address(b, cell)] = block.fast_slew[cell];
        }
        FuseWriter writer{fuses, layout.block_word_address(b)};
        block_word(writer, block.word);
        const unsigned power = mach5_power_code(layout, family, block.power);
        for (unsigned bit = 0; bit < 2; ++bit)
            image.electrical[layout.power_address(b, bit)] = power >> bit & 1;
    }
    for (unsigned clock = 0; clock < 4; ++clock) {
        require(physical.clock_selects[clock] < 4, "MACH 5 clock select out of range");
        for (unsigned bit = 0; bit < 2; ++bit)
            fuses[layout.clock_select_address(clock, bit)] = physical.clock_selects[clock] >> bit & 1;
    }
    for (unsigned segment = 0; segment < layout.segments; ++segment)
        for (unsigned line = 0; line < layout.lines; ++line) {
            const auto index      = std::size_t(layout.lines) * segment + line;
            const unsigned select = physical.level3_selects[index];
            require(select < 4 && physical.level3_listens[index] < 2, "MACH 5 level-3 select out of range");
            for (unsigned bit = 0; bit < 2; ++bit)
                fuses[layout.level3_select_address(segment, line, bit)] = select >> bit & 1;
            fuses[layout.level3_direction_address(segment, line)] = physical.level3_listens[index];
        }
    image.electrical[layout.turbo_address()] = physical.turbo;
    if (family == Mach5Family::M5A)
        image.electrical[layout.pull_up_address()] = physical.pull_up;
    return image;
}

Mach5Physical decode_mach5(const Mach5DeviceLayout& layout, Mach5Family family, const FuseImage& image)
{
    require(image.fuses.size() == layout.fuse_count() && image.electrical.size() == layout.electrical_count(family),
            "MACH 5 image differs from the device dimensions");
    for (const auto* bits : {&image.fuses, &image.electrical})
        require(std::all_of(bits->begin(), bits->end(), [](std::uint8_t bit) { return bit < 2; }),
                "A fuse value must be zero or one");
    const auto& fuses = image.fuses;
    auto physical     = empty_mach5(layout);
    for (unsigned b = 0; b < layout.blocks(); ++b) {
        auto& block = physical.blocks[b];
        for (unsigned input = 0; input < Mach5DeviceLayout::inputs_per_block; ++input) {
            block.level1_selects[input] = 0;
            for (unsigned bit = 0; bit < 3; ++bit)
                block.level1_selects[input] |= std::uint8_t(fuses[layout.level1_address(b, input, bit)] << bit);
            block.level1_spares[input] = fuses[layout.level1_spare_address(b, input)];
        }
        for (unsigned element = 0; element < Mach5DeviceLayout::elements_per_block; ++element)
            block.level2_selects[element] = std::uint8_t(fuses[layout.level2_address(b, element, 0)] |
                                                         fuses[layout.level2_address(b, element, 1)] << 1);
        const auto get_term = [&](unsigned row, Mach5Physical::Term& term) {
            for (unsigned input = 0; input < Mach5DeviceLayout::inputs_per_block; ++input)
                term[input] =
                    static_cast<Mach5Physical::Literal>(fuses[layout.literal_address(b, row, input, false)] |
                                                        fuses[layout.literal_address(b, row, input, true)] << 1);
        };
        for (unsigned term = 0; term < block.control_terms.size(); ++term)
            get_term(Mach5DeviceLayout::first_control_row + term, block.control_terms[term]);
        for (unsigned term = 0; term < block.cluster_terms.size(); ++term)
            get_term(Mach5DeviceLayout::first_cluster_row + term, block.cluster_terms[term]);
        for (unsigned cell = 0; cell < Mach5DeviceLayout::cells_per_block; ++cell) {
            FuseReader reader{fuses, layout.macrocell_address(b, cell)};
            macrocell_word(reader, block.macrocells[cell]);
            block.fast_slew[cell] = image.electrical[layout.slew_address(b, cell)];
        }
        FuseReader reader{fuses, layout.block_word_address(b)};
        block_word(reader, block.word);
        const unsigned power =
            image.electrical[layout.power_address(b, 0)] | image.electrical[layout.power_address(b, 1)] << 1;
        for (auto level : {Mach5Power::Low, Mach5Power::MediumLow, Mach5Power::MediumHigh, Mach5Power::High})
            if (mach5_power_code(layout, family, level) == power)
                block.power = level;
    }
    for (unsigned clock = 0; clock < 4; ++clock)
        physical.clock_selects[clock] = std::uint8_t(fuses[layout.clock_select_address(clock, 0)] |
                                                     fuses[layout.clock_select_address(clock, 1)] << 1);
    for (unsigned segment = 0; segment < layout.segments; ++segment)
        for (unsigned line = 0; line < layout.lines; ++line) {
            const auto index               = std::size_t(layout.lines) * segment + line;
            physical.level3_selects[index] = std::uint8_t(fuses[layout.level3_select_address(segment, line, 0)] |
                                                          fuses[layout.level3_select_address(segment, line, 1)] << 1);
            physical.level3_listens[index] = fuses[layout.level3_direction_address(segment, line)];
        }
    physical.turbo = image.electrical[layout.turbo_address()];
    if (family == Mach5Family::M5A)
        physical.pull_up = image.electrical[layout.pull_up_address()];
    return physical;
}

}  // namespace machxl
