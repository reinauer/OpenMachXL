#include "device_mach5.hpp"

#include <algorithm>
#include <iostream>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

using namespace machxl;

#define CHECK(condition)                                           \
    do {                                                           \
        if (!(condition))                                          \
            throw std::runtime_error("check failed: " #condition); \
    } while (false)

template <class F>
void rejects(F f)
{
    bool rejected = false;
    try {
        f();
    } catch (const std::invalid_argument&) {
        rejected = true;
    }
    CHECK(rejected);
}

using Layout = Mach5DeviceLayout;

// A layout by name. Passing a string literal to mach5_device_layout() where
// its result is bound to a reference makes GCC warn of a dangling reference.
static const Layout& device_layout(const char* name)
{
    const std::string text = name;
    return mach5_device_layout(text);
}

static bool same(const Mach5Fuse& fuse, Mach5Field field, unsigned block, unsigned index, unsigned bit)
{
    return fuse.field == field && fuse.block == block && fuse.index == index && fuse.bit == bit;
}

// Every main fuse belongs to exactly one field, and fuse() names the field
// that an address function placed there.
static void check_fuse_partition(const Layout& d)
{
    std::vector<std::uint8_t> owners(d.fuse_count(), 0);
    const auto claim = [&](std::size_t address, Mach5Field field, unsigned block, unsigned index, unsigned bit) {
        CHECK(address < owners.size());
        ++owners[address];
        CHECK(same(d.fuse(address), field, block, index, bit));
    };
    for (unsigned block = 0; block < d.blocks(); ++block) {
        for (unsigned input = 0; input < Layout::inputs_per_block; ++input) {
            for (unsigned bit = 0; bit < 3; ++bit)
                claim(d.level1_address(block, input, bit), Mach5Field::Level1Select, block, input, bit);
            claim(d.level1_spare_address(block, input), Mach5Field::Level1Spare, block, input, 0);
        }
        for (unsigned element = 0; element < Layout::elements_per_block; ++element)
            for (unsigned bit = 0; bit < 2; ++bit)
                claim(d.level2_address(block, element, bit), Mach5Field::Level2Select, block, element, bit);
        for (unsigned term = 0; term < Layout::control_terms; ++term)
            for (unsigned column = 0; column < Layout::row_width; ++column)
                claim(d.term_address(block, Layout::control_row(static_cast<Mach5Control>(term)), column),
                      Mach5Field::ControlTerm, block, term, column);
        for (unsigned cluster = 0; cluster < Layout::cells_per_block; ++cluster)
            for (unsigned term = 0; term < Layout::terms_per_cluster; ++term)
                for (unsigned column = 0; column < Layout::row_width; ++column)
                    claim(d.term_address(block, Layout::cluster_row(cluster, term), column), Mach5Field::ClusterTerm,
                          block, Layout::terms_per_cluster * cluster + term, column);
        for (unsigned cell = 0; cell < Layout::cells_per_block; ++cell)
            for (unsigned bit = 0; bit < Mach5MacrocellWord::bits; ++bit)
                claim(d.macrocell_address(block, cell) + bit, Mach5Field::MacrocellWord, block, cell, bit);
        for (unsigned bit = 0; bit < Mach5BlockWord::bits; ++bit)
            claim(d.block_word_address(block) + bit, Mach5Field::BlockWord, block, 0, bit);
    }
    for (unsigned clock = 0; clock < 4; ++clock)
        for (unsigned bit = 0; bit < 2; ++bit)
            claim(d.clock_select_address(clock, bit), Mach5Field::ClockSelect, 0, clock, bit);
    for (unsigned segment = 0; segment < d.segments; ++segment)
        for (unsigned line = 0; line < d.lines; ++line) {
            for (unsigned bit = 0; bit < 2; ++bit)
                claim(d.level3_select_address(segment, line, bit), Mach5Field::Level3Select, segment, line, bit);
            claim(d.level3_direction_address(segment, line), Mach5Field::Level3Direction, segment, line, 0);
        }
    CHECK(std::all_of(owners.begin(), owners.end(), [](std::uint8_t count) { return count == 1; }));
}

// Every electrical fuse of a family has exactly one meaning.
static void check_electrical_partition(const Layout& d, Mach5Family family)
{
    std::vector<std::uint8_t> owners(d.electrical_count(family), 0);
    const auto claim = [&](std::size_t address) {
        CHECK(address < owners.size());
        ++owners[address];
    };
    for (unsigned block = 0; block < d.blocks(); ++block) {
        claim(d.power_address(block, 0));
        claim(d.power_address(block, 1));
        for (unsigned cell = 0; cell < Layout::cells_per_block; ++cell)
            claim(d.slew_address(block, cell));
    }
    claim(d.turbo_address());
    if (family == Mach5Family::M5A)
        claim(d.pull_up_address());
    CHECK(std::all_of(owners.begin(), owners.end(), [](std::uint8_t count) { return count == 1; }));
}

// The electrical fuses at 1 when one block has the given power and fast
// outputs on the given macrocells.
static std::vector<std::size_t> electrical_ones(const std::string& device, Mach5Family family, unsigned block,
                                                Mach5Power power, const std::vector<unsigned>& fast, bool turbo,
                                                bool pull_up = false)
{
    const auto& d = mach5_device_layout(device);
    std::vector<std::size_t> ones;
    for (unsigned bit = 0; bit < 2; ++bit)
        if (mach5_power_code(d, family, power) >> bit & 1)
            ones.push_back(d.power_address(block, bit));
    for (auto cell : fast)
        ones.push_back(d.slew_address(block, cell));
    if (turbo)
        ones.push_back(d.turbo_address());
    if (pull_up)
        ones.push_back(d.pull_up_address());
    std::sort(ones.begin(), ones.end());
    return ones;
}

static void check_tables(const Layout& d)
{
    CHECK(d.level1_lines.size() == 4 * Layout::inputs_per_block * Layout::level1_choices);
    CHECK(d.level2_lines.size() == 4 * Layout::elements_per_block * Layout::level2_choices);
    CHECK(d.level3_lines.size() == d.segments * d.lines * Layout::level3_choices);
    CHECK(d.clock_lines.size() == 4 * Layout::clock_choices);
    const auto distinct_lines = [](const std::vector<std::uint8_t>& lines, unsigned choices) {
        for (std::size_t first = 0; first < lines.size(); first += choices) {
            std::set<unsigned> seen(lines.begin() + first, lines.begin() + first + choices);
            if (seen.size() != choices || *seen.rbegin() >= Layout::segment_lines)
                return false;
        }
        return true;
    };
    // The selects of one switch reach different lines of the segment.
    CHECK(distinct_lines(d.level1_lines, Layout::level1_choices));
    CHECK(distinct_lines(d.level2_lines, Layout::level2_choices));
    CHECK(distinct_lines(d.level3_lines, Layout::level3_choices));
    CHECK(distinct_lines(d.clock_lines, Layout::clock_choices));
    for (unsigned clock = 0; clock < 4; ++clock)
        CHECK(d.clock_segments[clock] < d.segments);
    // The accessors read the tables block by block of a segment.
    for (unsigned block = 0; block < d.blocks(); ++block) {
        CHECK(d.level1_line(block, 31, 6) == d.level1_lines[(block % 4 * 32 + 31) * 7 + 6]);
        CHECK(d.level2_line(block, 31, 2) == d.level2_lines[(block % 4 * 32 + 31) * 3 + 2]);
    }
    CHECK(d.level3_line(d.segments - 1, d.lines - 1, 2) == d.level3_lines.back());
    CHECK(d.clock_line(3, 2) == d.clock_lines.back());
}

static void check_pins(const Layout& d)
{
    CHECK(d.pad_pins.size() == d.macrocells);
    std::vector<Mach5PinKind> kinds(d.pins + 1, Mach5PinKind::Unconnected);
    const auto claim = [&](unsigned pin, Mach5PinKind kind) {
        CHECK(pin >= 1 && pin <= d.pins && kinds[pin] == Mach5PinKind::Unconnected);
        kinds[pin] = kind;
    };
    unsigned bonded = 0;
    for (unsigned block = 0; block < d.blocks(); ++block)
        for (unsigned pad = 0; pad < Layout::cells_per_block; ++pad)
            if (const unsigned pin = d.pad_pin(block, pad)) {
                claim(pin, Mach5PinKind::Io);
                const auto found = d.pin(pin);
                CHECK(found.block == block && found.pad == pad);
                ++bonded;
            }
    for (unsigned clock = 0; clock < 4; ++clock) {
        claim(d.clock_pins[clock], Mach5PinKind::Clock);
        CHECK(d.pin(d.clock_pins[clock]).clock == clock);
        claim(d.jtag_pins[clock], Mach5PinKind::Jtag);
    }
    CHECK(std::is_sorted(d.jtag_pins.begin(), d.jtag_pins.end()));
    for (auto pin : d.ground_pins)
        claim(pin, Mach5PinKind::Ground);
    for (auto pin : d.supply_pins)
        claim(pin, Mach5PinKind::Supply);
    std::set<std::string> names;
    for (unsigned pin = 1; pin <= d.pins; ++pin) {
        CHECK(d.pin(pin).kind == kinds[pin]);
        const auto name = d.pin_name(pin);
        CHECK(d.pin_number(name) == pin && names.insert(name).second);
        CHECK(d.ball_grid == (name[0] >= 'A'));
    }
    CHECK(d.pin_number("0") == 0 && d.pin_number("A0") == 0 && d.pin_number("") == 0);
    CHECK(d.pin_number(std::to_string(d.pins + 1)) == 0);
    const auto unconnected = unsigned(std::count(kinds.begin() + 1, kinds.end(), Mach5PinKind::Unconnected));
    CHECK(bonded + 8 + d.ground_pins.size() + d.supply_pins.size() + unconnected == d.pins);
    rejects([&] { d.pin(0); });
    rejects([&] { d.pin(d.pins + 1); });
    rejects([&] { d.pin_name(0); });
    rejects([&] { d.pad_pin(d.blocks(), 0); });
}

static unsigned unconnected_pins(const Layout& d)
{
    unsigned count = 0;
    for (unsigned pin = 1; pin <= d.pins; ++pin)
        count += d.pin(pin).kind == Mach5PinKind::Unconnected;
    return count;
}

static unsigned bonded_pads(const Layout& d)
{
    return unsigned(d.pad_pins.size() - std::count(d.pad_pins.begin(), d.pad_pins.end(), 0));
}

// Signal on an I/O pin of a DesignDirect fit: pin or ball, block, macrocell.
static bool placed(const Layout& d, const char* pin, unsigned block, unsigned pad)
{
    const unsigned number = d.pin_number(pin);
    if (number == 0)
        return false;
    const auto found = d.pin(number);
    return found.kind == Mach5PinKind::Io && found.block == block && found.pad == pad &&
           d.pad_pin(block, pad) == number;
}

static bool pin_is(const Layout& d, const char* pin, Mach5PinKind kind)
{
    const unsigned number = d.pin_number(pin);
    return number != 0 && d.pin(number).kind == kind;
}

int main()
{
    // The six dies: macrocells, segments, segment-interconnect lines, QF,
    // length of the E field (one more on M5A) and number of packages.
    struct Die
    {
        unsigned macrocells, segments, lines;
        std::size_t fuses;
        unsigned electrical, packages;
    };
    const Die dies[] = {{128, 2, 128, 41328, 145, 5},  {192, 3, 128, 61988, 217, 6},  {256, 4, 128, 82648, 289, 6},
                        {320, 5, 152, 103668, 361, 4}, {384, 6, 164, 124616, 433, 4}, {512, 8, 192, 166824, 577, 5}};
    const auto names = mach5_device_names();
    CHECK(names.size() == 30);
    CHECK(std::set<std::string>(names.begin(), names.end()).size() == names.size());
    for (const auto& die : dies) {
        unsigned packages = 0;
        for (const auto& name : names) {
            const auto& d = mach5_device_layout(name);
            if (d.macrocells != die.macrocells)
                continue;
            ++packages;
            CHECK(d.device == name && name == "MACH" + std::to_string(die.macrocells) + name.substr(name.size() - 3));
            CHECK(d.segments == die.segments && d.blocks() == 4 * die.segments && d.lines == die.lines);
            CHECK(d.fuse_count() == die.fuses);
            CHECK(d.fuse_count() == d.segments * (4 * 5069 + 3 * d.lines) + 8);
            CHECK(d.electrical_count(Mach5Family::M5) == die.electrical);
            CHECK(d.electrical_count(Mach5Family::M5LV) == die.electrical);
            CHECK(d.electrical_count(Mach5Family::M5A) == die.electrical + 1);
            check_fuse_partition(d);
            check_electrical_partition(d, Mach5Family::M5);
            check_electrical_partition(d, Mach5Family::M5A);
            check_tables(d);
            check_pins(d);
            // Levels 1 and 2 are the same on every die, the rest on every
            // package of a die.
            const auto& first = device_layout(("MACH" + std::to_string(die.macrocells) + "160").c_str());
            CHECK(d.level1_lines == mach5_device_layout("MACH128100").level1_lines);
            CHECK(d.level2_lines == mach5_device_layout("MACH128100").level2_lines);
            CHECK(d.level3_lines == first.level3_lines && d.clock_lines == first.clock_lines);
            CHECK(d.clock_segments == first.clock_segments);
        }
        CHECK(packages == die.packages);
    }
    rejects([] { mach5_device_layout("MACH128208"); });
    rejects([] { mach5_device_layout("mach128100"); });

    // Fuse addresses of a block.
    CHECK(Layout::block_fuses == 5069);
    const auto& m256 = device_layout("MACH256208");
    CHECK(m256.block_address(1) == 5069);
    CHECK(m256.level1_address(0, 0, 0) == 0 && m256.level1_address(0, 0, 1) == 1);
    CHECK(m256.level1_address(0, 31, 2) == 126 && m256.level1_spare_address(0, 31) == 127);
    CHECK(m256.level2_address(0, 0, 0) == 128 && m256.level2_address(0, 31, 1) == 191);
    CHECK(Layout::control_row(Mach5Control::OE0) == 3 && Layout::control_row(Mach5Control::RI0) == 5);
    CHECK(Layout::control_row(Mach5Control::CK0) == 8 && Layout::control_row(Mach5Control::CK3) == 11);
    CHECK(Layout::cluster_row(0, 0) == 12 && Layout::cluster_row(15, 3) == 75);
    CHECK(m256.term_address(0, 3, 0) == 192 && m256.term_address(0, 75, 63) == 4863);
    CHECK(m256.literal_address(2, 12, 5, false) == 2 * 5069 + 12 * 64 + 10);
    CHECK(m256.literal_address(2, 12, 5, true) == 2 * 5069 + 12 * 64 + 11);
    CHECK(m256.macrocell_address(0, 0) == 4864 && m256.macrocell_address(0, 15) == 5044);
    CHECK(m256.block_word_address(0) == 5056 && m256.block_word_address(15) == 15 * 5069 + 5056);
    // Fuses behind the blocks. The level-3 selects of a segment lie in four
    // groups: 32 lines each on this die, 38 on the 320-macrocell die.
    CHECK(m256.clock_select_address(0, 0) == 81104 && m256.clock_select_address(3, 1) == 81111);
    CHECK(m256.level3_select_address(0, 0, 0) == 81112 && m256.level3_select_address(0, 0, 1) == 81144);
    CHECK(m256.level3_select_address(0, 32, 0) == 81176 && m256.level3_select_address(1, 33, 1) == 81465);
    CHECK(m256.level3_direction_address(0, 0) == 82136 && m256.level3_direction_address(3, 127) == 82647);
    const auto& m320 = device_layout("MACH320160");
    CHECK(m320.clock_select_address(0, 0) == 101380);
    CHECK(m320.level3_select_address(4, 151, 0) == 102869 && m320.level3_select_address(4, 151, 1) == 102907);
    CHECK(m320.level3_direction_address(4, 151) == 103667);
    CHECK(same(m256.fuse(64), Mach5Field::Level1Select, 0, 0, 2));
    CHECK(same(m256.fuse(65), Mach5Field::Level1Spare, 0, 0, 0));
    CHECK(same(m256.fuse(5069 + 12 * 64 + 4 * 64 + 7), Mach5Field::ClusterTerm, 1, 4, 7));
    CHECK(same(m256.fuse(82647), Mach5Field::Level3Direction, 3, 127, 0));

    rejects([&] { m256.block_address(16); });
    rejects([&] { m256.level1_address(0, 32, 0); });
    rejects([&] { m256.level1_address(0, 0, 3); });
    rejects([&] { m256.level1_spare_address(0, 32); });
    rejects([&] { m256.level2_address(0, 32, 0); });
    rejects([&] { m256.level2_address(0, 0, 2); });
    rejects([&] { m256.term_address(0, 2, 0); });
    rejects([&] { m256.term_address(0, 76, 0); });
    rejects([&] { m256.term_address(0, 12, 64); });
    rejects([&] { m256.literal_address(0, 12, 32, false); });
    rejects([&] { m256.macrocell_address(0, 16); });
    rejects([&] { m256.block_word_address(16); });
    rejects([&] { m256.clock_select_address(4, 0); });
    rejects([&] { m256.level3_select_address(4, 0, 0); });
    rejects([&] { m256.level3_select_address(0, 128, 0); });
    rejects([&] { m256.level3_select_address(0, 0, 2); });
    rejects([&] { m256.level3_direction_address(0, 128); });
    rejects([&] { m256.fuse(82648); });
    rejects([&] { m256.power_address(16, 0); });
    rejects([&] { m256.slew_address(0, 16); });
    rejects([&] { m256.level1_line(16, 0, 0); });
    rejects([&] { m256.level1_line(0, 0, 7); });
    rejects([&] { m256.level2_line(0, 0, 3); });
    rejects([&] { m256.level3_line(0, 128, 0); });
    rejects([&] { m256.clock_line(4, 0); });
    rejects([] { Layout::cluster_row(16, 0); });
    rejects([] { Layout::cluster_row(0, 4); });

    // Routes read from JEDEC files of DesignDirect's fitter: the selects
    // that are programmed and the line they share.
    {
        // M5-320/120-7HC: the pin of pad 1 in block 1A drives line 113
        // (level-2 select 0, fuses 20438 and 20439), and array input 1 of
        // block 1B takes it (level-1 select 1, fuses 25347, 25348, 25411).
        CHECK(m320.level2_address(4, 16 + 1, 0) == 20438 && m320.level2_line(4, 16 + 1, 0) == 113);
        CHECK(m320.level1_address(5, 1, 0) == 25347 && m320.level1_address(5, 1, 2) == 25411);
        CHECK(m320.level1_line(5, 1, 1) == 113);
        // M5-128/68-15YC: the feedback of macrocell 7 in block 1B drives
        // line 119 of segment 1. Segment 1 drives segment-interconnect line
        // 35 from it (select 2), segment 0 listens on its line 102
        // (select 0), which array input 1 of block 0A takes (select 1).
        const auto& m128 = device_layout("MACH128100");
        CHECK(m128.level2_address(5, 7, 0) == 25487 && m128.level2_line(5, 7, 0) == 119);
        CHECK(m128.level3_select_address(1, 35, 0) == 40883 && m128.level3_select_address(1, 35, 1) == 40915);
        CHECK(m128.level3_direction_address(1, 35) == 41235 && m128.level3_line(1, 35, 2) == 119);
        CHECK(m128.level3_select_address(0, 35, 0) == 40627 && m128.level3_direction_address(0, 35) == 41107);
        CHECK(m128.level3_line(0, 35, 0) == 102 && m128.level1_line(0, 1, 1) == 102);
        CHECK(m128.level1_address(0, 1, 0) == 2 && m128.level1_address(0, 1, 2) == 66);
        // M5-128/68-10YC: CLOCK0 enters segment 0 on line 21 (select 0,
        // fuses 40552 and 40553), which array input 26 of block 0A takes
        // (select 5). CLOCK1 enters segment 1 on line 48; segment line 113
        // carries it to line 43 of segment 0 for array input 20 of block 0A
        // (select 3).
        CHECK(m128.clock_select_address(0, 0) == 40552 && m128.clock_segments[0] == 0);
        CHECK(m128.clock_line(0, 0) == 21 && m128.level1_line(0, 26, 5) == 21);
        CHECK(m128.clock_select_address(1, 0) == 40554 && m128.clock_segments[1] == 1);
        CHECK(m128.clock_line(1, 0) == 48 && m128.level3_line(1, 113, 0) == 48);
        CHECK(m128.level3_select_address(0, 113, 0) == 40769 && m128.level3_line(0, 113, 0) == 43);
        CHECK(m128.level1_line(0, 20, 3) == 43);
        // M5LV-384/160-10HC: CLOCK3 enters segment 4 on line 96 (select 2,
        // fuses 121662 and 121663). Segment 4 drives segment line 107 from
        // it (select 0); segment 3 listens on its line 114 (select 1, fuses
        // 122837, 122878 and 124231) for array input 7 of block 3D
        // (select 6).
        const auto& m384 = device_layout("MACH384208");
        CHECK(m384.clock_select_address(3, 0) == 121662 && m384.clock_segments[3] == 4);
        CHECK(m384.clock_line(3, 2) == 96 && m384.level3_line(4, 107, 0) == 96);
        CHECK(m384.level3_select_address(3, 107, 0) == 122837 && m384.level3_select_address(3, 107, 1) == 122878);
        CHECK(m384.level3_direction_address(3, 107) == 124231 && m384.level3_line(3, 107, 1) == 114);
        CHECK(m384.level1_line(15, 7, 6) == 114);
    }

    // The segment each clock pin enters.
    const std::array<unsigned, 4> clock_segments[] = {{0, 1, 1, 0}, {0, 1, 2, 2}, {0, 1, 2, 3},
                                                      {0, 1, 2, 3}, {0, 1, 3, 4}, {0, 1, 4, 5}};
    for (unsigned n = 0; n < 6; ++n)
        CHECK(mach5_device_layout("MACH" + std::to_string(dies[n].macrocells) + "160").clock_segments ==
              clock_segments[n]);

    // Electrical fuses.
    {
        const auto& m128 = device_layout("MACH128100");
        CHECK(m128.power_address(7, 0) == 0 && m128.power_address(7, 1) == 1);
        CHECK(m128.slew_address(7, 15) == 2 && m128.slew_address(7, 0) == 17);
        CHECK(m128.power_address(0, 0) == 126 && m128.turbo_address() == 144 && m128.pull_up_address() == 145);
    }
    // Power codes. M5 parts exchange the two middle codes on the dies with
    // fewer than five segments: the die of 256 macrocells is the last that
    // does, the die of 320 the first that does not.
    CHECK(device_layout("MACH256208").segments == 4 && device_layout("MACH320208").segments == 5);
    for (const char* device : {"MACH128100", "MACH192160", "MACH256208"}) {
        const auto& d = device_layout(device);
        CHECK(mach5_power_code(d, Mach5Family::M5, Mach5Power::High) == 3);
        CHECK(mach5_power_code(d, Mach5Family::M5, Mach5Power::MediumHigh) == 1);
        CHECK(mach5_power_code(d, Mach5Family::M5, Mach5Power::MediumLow) == 2);
        CHECK(mach5_power_code(d, Mach5Family::M5, Mach5Power::Low) == 0);
    }
    for (const char* device : {"MACH128100", "MACH256208", "MACH320208", "MACH384208", "MACH512352"}) {
        const auto& d = device_layout(device);
        for (auto family : {Mach5Family::M5, Mach5Family::M5A, Mach5Family::M5LV}) {
            if (family == Mach5Family::M5 && d.segments < 5)
                continue;
            CHECK(mach5_power_code(d, family, Mach5Power::High) == 3);
            CHECK(mach5_power_code(d, family, Mach5Power::MediumHigh) == 2);
            CHECK(mach5_power_code(d, family, Mach5Power::MediumLow) == 1);
            CHECK(mach5_power_code(d, family, Mach5Power::Low) == 0);
        }
    }
    // E fields in JEDEC files of DesignDirect's fitter, by the positions of
    // their ones. Each design uses one block, 1A unless noted; its outputs
    // are fast unless noted.
    using Ones = std::vector<std::size_t>;
    // M5-128/68-10YC: outputs on macrocells 2, 4, 8, 11 and 12, two of them
    // (8 and 11) slow.
    CHECK(electrical_ones("MACH128100", Mach5Family::M5, 4, Mach5Power::High, {2, 4, 12}, true) ==
          Ones({54, 55, 59, 67, 69, 144}));
    // M5-128/104-7YC, medium high, and the same design at low power, where
    // the turbo fuse is 0 too.
    CHECK(electrical_ones("MACH128144", Mach5Family::M5, 4, Mach5Power::MediumHigh, {0, 3, 5, 8, 11}, true) ==
          Ones({54, 60, 63, 66, 68, 71, 144}));
    CHECK(electrical_ones("MACH128144", Mach5Family::M5, 4, Mach5Power::Low, {0, 3, 5, 8, 11}, false) ==
          Ones({60, 63, 66, 68, 71}));
    // M5LV-128/104-5VC, medium high.
    CHECK(electrical_ones("MACH128144", Mach5Family::M5LV, 4, Mach5Power::MediumHigh, {0, 3, 5, 8, 11}, true) ==
          Ones({55, 60, 63, 66, 68, 71, 144}));
    // M5-192/120-7YC, medium low, and M5A-192/120-5YC, medium high.
    CHECK(electrical_ones("MACH192160", Mach5Family::M5, 4, Mach5Power::MediumLow, {2, 4, 10, 11, 12}, true) ==
          Ones({127, 131, 132, 133, 139, 141, 216}));
    CHECK(electrical_ones("MACH192160", Mach5Family::M5A, 4, Mach5Power::MediumHigh, {2, 4, 10, 11, 12}, true) ==
          Ones({127, 131, 132, 133, 139, 141, 216}));
    // M5A-128/120-5YC, medium low, and at high power with pull-ups.
    CHECK(electrical_ones("MACH128160", Mach5Family::M5A, 4, Mach5Power::MediumLow, {1, 3, 5, 9, 11}, true) ==
          Ones({54, 60, 62, 66, 68, 70, 144}));
    CHECK(electrical_ones("MACH128160", Mach5Family::M5A, 4, Mach5Power::High, {1, 3, 5, 9, 11}, true, true) ==
          Ones({54, 55, 60, 62, 66, 68, 70, 144, 145}));
    // M5LV-256/160-5YC, medium low.
    CHECK(electrical_ones("MACH256208", Mach5Family::M5LV, 4, Mach5Power::MediumLow, {1, 3, 5, 9, 11}, true) ==
          Ones({198, 204, 206, 210, 212, 214, 288}));
    // M5-512/256-7AC: block 1D.
    CHECK(electrical_ones("MACH512352", Mach5Family::M5, 7, Mach5Power::High, {2, 3, 7, 11}, true) ==
          Ones({432, 433, 438, 442, 446, 447, 576}));
    // The M5 dies of five and more segments at the middle levels:
    // M5-320/160-7HC, medium high and medium low; M5-384/160-10HC, medium
    // high; M5-512/256-7AC, medium low.
    CHECK(electrical_ones("MACH320208", Mach5Family::M5, 4, Mach5Power::MediumHigh, {1, 3, 5, 9, 11}, true) ==
          Ones({271, 276, 278, 282, 284, 286, 360}));
    CHECK(electrical_ones("MACH320208", Mach5Family::M5, 4, Mach5Power::MediumLow, {1, 3, 5, 9, 11}, true) ==
          Ones({270, 276, 278, 282, 284, 286, 360}));
    CHECK(electrical_ones("MACH384208", Mach5Family::M5, 4, Mach5Power::MediumHigh, {2, 4, 8, 11, 12}, true) ==
          Ones({343, 347, 348, 351, 355, 357, 432}));
    CHECK(electrical_ones("MACH512352", Mach5Family::M5, 4, Mach5Power::MediumLow, {1, 3, 5, 9, 11}, true) ==
          Ones({486, 492, 494, 498, 500, 502, 576}));

    // Pins of DesignDirect fits: the NOTE PINS entries of their JEDEC files
    // with the block and macrocell of the fitter's placement, and the pin
    // listing of its report.
    {
        // M5-128/68-10YC, 100-pin PQFP.
        const auto& d = device_layout("MACH128100");
        CHECK(placed(d, "95", 0, 4) && placed(d, "20", 5, 3) && placed(d, "46", 7, 7) && placed(d, "33", 4, 11));
        CHECK(d.clock_pins == (std::array<unsigned, 4>{13, 18, 63, 68}));
        CHECK(d.jtag_pins == (std::array<unsigned, 4>{3, 28, 53, 78}));
        // The report has supply on pins 64 and 65 and ground on 66 and 67.
        CHECK(pin_is(d, "64", Mach5PinKind::Supply) && pin_is(d, "65", Mach5PinKind::Supply));
        CHECK(pin_is(d, "66", Mach5PinKind::Ground) && pin_is(d, "67", Mach5PinKind::Ground));
        CHECK(bonded_pads(d) == 68 && unconnected_pins(d) == 0);
    }
    {
        // M5-128/68-7VC, 100-pin TQFP.
        const auto& d = device_layout("MACH128101");
        CHECK(placed(d, "19", 5, 7) && placed(d, "21", 5, 11) && placed(d, "35", 4, 2) && placed(d, "34", 4, 3));
        CHECK(d.clock_pins == (std::array<unsigned, 4>{11, 15, 61, 64}));
        CHECK(d.jtag_pins == (std::array<unsigned, 4>{1, 25, 51, 74}));
        CHECK(pin_is(d, "36", Mach5PinKind::Unconnected) && pin_is(d, "85", Mach5PinKind::Unconnected));
        CHECK(pin_is(d, "98", Mach5PinKind::Unconnected) && unconnected_pins(d) == 3);
    }
    {
        // M5-128/104-7YC, 144-pin PQFP: a clock on pin 17 uses CLOCK0, one
        // on pin 89 CLOCK2.
        const auto& d = device_layout("MACH128144");
        CHECK(placed(d, "52", 4, 0) && placed(d, "41", 4, 11) && placed(d, "131", 0, 2) && placed(d, "139", 0, 10));
        CHECK(d.clock_pins == (std::array<unsigned, 4>{17, 20, 89, 92}));
        CHECK(d.jtag_pins == (std::array<unsigned, 4>{1, 36, 73, 108}));
    }
    {
        // M5-256/160-7YC, 208-pin PQFP.
        const auto& d = device_layout("MACH256208");
        CHECK(placed(d, "200", 0, 0) && placed(d, "7", 0, 13) && placed(d, "2", 0, 8) && placed(d, "61", 4, 0));
        CHECK(d.clock_pins == (std::array<unsigned, 4>{25, 28, 129, 132}));
        CHECK(d.jtag_pins == (std::array<unsigned, 4>{1, 52, 105, 156}));
        CHECK(bonded_pads(d) == 160);
    }
    {
        // M5LV-320/192-7AC and M5A-384/192-5AC, 256-ball BGA.
        const auto& d = device_layout("MACH320256");
        CHECK(d.ball_grid && d.pin_name(1) == "A20" && d.pin_name(256) == "Y1");
        CHECK(placed(d, "Y16", 5, 1) && placed(d, "W13", 5, 9) && placed(d, "V13", 5, 6));
        const auto& e = device_layout("MACH384256");
        CHECK(placed(e, "W19", 5, 2) && placed(e, "V15", 5, 12) && placed(e, "Y17", 5, 13));
        for (const auto* layout : {&d, &e}) {
            CHECK(layout->pin_name(layout->clock_pins[0]) == "K19" && layout->pin_name(layout->clock_pins[1]) == "L19");
            CHECK(layout->pin_name(layout->clock_pins[2]) == "L2" && layout->pin_name(layout->clock_pins[3]) == "K2");
            CHECK(pin_is(*layout, "E17", Mach5PinKind::Jtag) && pin_is(*layout, "T17", Mach5PinKind::Jtag));
            CHECK(pin_is(*layout, "E4", Mach5PinKind::Jtag) && pin_is(*layout, "T4", Mach5PinKind::Jtag));
            CHECK(bonded_pads(*layout) == 192 && unconnected_pins(*layout) == 0);
        }
    }
    {
        // M5-512/256-7AC, 352-ball BGA.
        const auto& d = device_layout("MACH512352");
        CHECK(d.ball_grid && d.pin_name(1) == "A26" && d.pin_name(352) == "AF1");
        CHECK(placed(d, "P25", 7, 0) && placed(d, "R23", 7, 7) && placed(d, "V26", 7, 11));
        CHECK(d.pin_name(d.clock_pins[0]) == "N24" && d.pin_name(d.clock_pins[1]) == "P26");
        CHECK(d.pin_name(d.clock_pins[2]) == "P3" && d.pin_name(d.clock_pins[3]) == "N1");
        CHECK(pin_is(d, "C24", Mach5PinKind::Jtag) && pin_is(d, "AC23", Mach5PinKind::Jtag));
        CHECK(pin_is(d, "D4", Mach5PinKind::Jtag) && pin_is(d, "AD3", Mach5PinKind::Jtag));
        CHECK(bonded_pads(d) == 256 && unconnected_pins(d) == 34);
        CHECK(d.pin_number("A27") == 0 && d.pin_number("E5") == 0 && d.pin_number("I1") == 0);
    }

    // Cluster steering.
    const auto range = [](unsigned cell) {
        const auto clusters = mach5_steering_clusters(cell);
        return std::make_pair(clusters.first, clusters.last);
    };
    CHECK(range(0) == std::make_pair(0u, 4u) && range(3) == std::make_pair(0u, 7u));
    CHECK(range(4) == std::make_pair(0u, 7u) && range(7) == std::make_pair(3u, 10u));
    CHECK(range(8) == std::make_pair(5u, 12u) && range(11) == std::make_pair(8u, 15u));
    CHECK(range(12) == std::make_pair(8u, 15u) && range(15) == std::make_pair(11u, 15u));
    for (unsigned cluster = 0; cluster < 16; ++cluster) {
        // A cluster can stay with its own macrocell, and a steer value
        // names at most one macrocell in reach.
        CHECK(mach5_steering_target(cluster, cluster % 8) == int(cluster));
        for (unsigned cell = 0; cell < 16; ++cell) {
            const bool reach = cluster >= range(cell).first && cluster <= range(cell).second;
            CHECK(reach == (mach5_steering_target(cluster, cell % 8) == int(cell)));
        }
    }
    CHECK(mach5_steering_target(0, 7) == -1 && mach5_steering_target(15, 0) == -1);
    CHECK(mach5_steering_target(4, 0) == 0 && mach5_steering_target(5, 0) == 8);
    rejects([] { mach5_steering_clusters(16); });
    rejects([] { mach5_steering_target(16, 0); });
    rejects([] { mach5_steering_target(0, 8); });

    // Parts.
    const auto& parts = mach5_parts();
    CHECK(parts.size() == 76);
    unsigned families[3] = {};
    for (const auto& part : parts) {
        ++families[static_cast<unsigned>(part.family)];
        const char* prefix[] = {"M5-", "M5A-", "M5LV-"};
        CHECK(part.type.rfind(prefix[static_cast<unsigned>(part.family)], 0) == 0);
        // The part type names the macrocells and the I/O pins.
        const auto& d   = mach5_device_layout(part.device);
        const auto dash = part.type.find('-'), slash = part.type.find('/');
        CHECK(std::stoul(part.type.substr(dash + 1, slash - dash - 1)) == d.macrocells);
        CHECK(std::stoul(part.type.substr(slash + 1)) == bonded_pads(d));
        CHECK(std::stoul(part.package) == d.pins);
        CHECK(d.ball_grid == (part.package.find("BGA") != std::string::npos));
        CHECK(mach5_find_part(part.type, part.package_letter) == &part);
        CHECK(mach5_find_part(part.type + "-10" + part.package_letter + "C") == &part);
    }
    CHECK(families[0] == 27 && families[1] == 23 && families[2] == 26);
    // Part numbers of DesignDirect fits and the devices their JEDEC files
    // are for.
    const auto device_of = [](const char* number) {
        const auto* part = mach5_find_part(number);
        return part ? part->device : std::string();
    };
    CHECK(device_of("M5-128/68-7VC") == "MACH128101" && device_of("M5-128/68-10YC") == "MACH128100");
    CHECK(device_of("M5-192/104-7YC") == "MACH192144" && device_of("M5-256/160-7YC") == "MACH256208");
    CHECK(device_of("M5-320/120-7HC") == "MACH320160" && device_of("M5-384/184-7HC") == "MACH384240");
    CHECK(device_of("M5-512/256-7AC") == "MACH512352" && device_of("M5A-512/256-5AC") == "MACH512352");
    CHECK(device_of("M5LV-128/68-5VC") == "MACH128101" && device_of("M5LV-256/104-5VC") == "MACH256144");
    CHECK(device_of("M5LV-320/192-7AC") == "MACH320256" && device_of("M5A-384/192-5AC") == "MACH384256");
    CHECK(mach5_find_part("M5-256/160-7YI") != nullptr);
    CHECK(mach5_find_part("M5-256/160", 'Y')->package == "208PQFP");
    CHECK(mach5_find_part("M5-256/160", 'V') == nullptr && mach5_find_part("M5-256/161", 'Y') == nullptr);
    CHECK(mach5_find_part("M5-256/160") == nullptr && mach5_find_part("M5-256/160-C") == nullptr);
    CHECK(mach5_find_part("M5-256/160-7Y") == nullptr && mach5_find_part("M5-256/160-7YX") == nullptr);
    CHECK(mach5_find_part("M5-256/160-7VC") == nullptr && mach5_find_part("") == nullptr);
    // The speed can be left out.
    CHECK(mach5_find_part("M5-256/160-YC") == mach5_find_part("M5-256/160-7YC"));

    // A design names its part by the ordering part number, or by the device
    // with A or LV behind it for the M5A or the M5LV part. A device name
    // tells no speed. Letter case is ignored.
    {
        const auto numbered = mach5_select("m5a-192/120-5yc");
        CHECK(numbered.part == mach5_find_part("M5A-192/120", 'Y') && numbered.number == "M5A-192/120-5YC");
        const auto m5 = mach5_select("MACH128100");
        CHECK(m5.part == mach5_find_part("M5-128/68", 'Y') && m5.number == "M5-128/68-YC");
        const auto m5a = mach5_select("mach128100a");
        CHECK(m5a.part == mach5_find_part("M5A-128/68", 'Y') && m5a.number == "M5A-128/68-YC");
        const auto m5lv = mach5_select("MACH128101LV");
        CHECK(m5lv.part == mach5_find_part("M5LV-128/68", 'V') && m5lv.number == "M5LV-128/68-VC");
        // Two packages share MACH128144: the first part of the list is named.
        CHECK(mach5_select("MACH128144LV").number == "M5LV-128/104-VC");
        // No M5A part has the 208-pin package of the 192-macrocell die.
        CHECK(!mach5_select("MACH192208A").part && mach5_select("MACH192208").part);
        CHECK(!mach5_select("M5-256/160-7VC").part && !mach5_select("MACH131").part && !mach5_select("").part);
        for (const auto& part : parts) {
            const auto selected = mach5_select(part.type + "-7" + part.package_letter + "C");
            CHECK(selected.part == &part && mach5_find_part(selected.number) == &part);
            const char* suffix[] = {"", "A", "LV"};
            const auto named     = mach5_select(part.device + suffix[static_cast<unsigned>(part.family)]);
            CHECK(named.part && named.part->family == part.family && named.part->device == part.device);
            CHECK(mach5_find_part(named.number) == named.part);
        }
    }

    std::cout << "MACH 5 device layout tests passed\n";
}
