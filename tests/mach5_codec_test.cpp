#include "device_mach5.hpp"

#include <algorithm>
#include <cstdio>
#include <iostream>
#include <random>
#include <stdexcept>
#include <string>
#include <utility>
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

using Layout   = Mach5DeviceLayout;
using Physical = Mach5Physical;
using Literal  = Mach5Physical::Literal;
using Fuses    = std::vector<std::size_t>;

// A layout by name. Passing a string literal to mach5_device_layout() where
// its result is bound to a reference makes GCC warn of a dangling reference.
static const Layout& device_layout(const char* name)
{
    const std::string text = name;
    return mach5_device_layout(text);
}

// An erased device has every main fuse at 1 and every electrical fuse at 0.
// These list what an image changes: the main fuses at 0 and the electrical
// fuses at 1.
static Fuses programmed(const FuseImage& image)
{
    Fuses result;
    for (std::size_t address = 0; address < image.fuses.size(); ++address)
        if (!image.fuses[address])
            result.push_back(address);
    return result;
}

static Fuses charged(const FuseImage& image)
{
    Fuses result;
    for (std::size_t address = 0; address < image.electrical.size(); ++address)
        if (image.electrical[address])
            result.push_back(address);
    return result;
}

// The fuses at 0 of a field of `width` fuses from `first` that holds `value`.
static Fuses zeros(std::size_t first, unsigned width, unsigned value)
{
    Fuses result;
    for (unsigned bit = 0; bit < width; ++bit)
        if (!(value >> bit & 1))
            result.push_back(first + bit);
    return result;
}

// The tests address the 128-macrocell die, which has 8 blocks, by plain
// arithmetic: block b begins at fuse 5069 * b.
constexpr unsigned test_block     = 5;
constexpr std::size_t block_base  = 5069 * test_block;
constexpr std::size_t global_base = 5069 * 8;

static void check_erased_device(const Layout& d, Mach5Family family)
{
    const auto image = encode_mach5(d, family, empty_mach5(d), "DESIGN");
    CHECK(image.layout == JedecLayout::Mach5);
    CHECK(image.device == d.device && image.design == "DESIGN" && image.pin_count == d.pins);
    CHECK(image.fuses.size() == d.fuse_count() && image.electrical.size() == d.electrical_count(family));
    CHECK(programmed(image).empty() && charged(image).empty());
    const auto again = encode_mach5(d, family, decode_mach5(d, family, image));
    CHECK(again.fuses == image.fuses && again.electrical == image.electrical);
}

// Every fuse pattern is some device: decoding and encoding it changes
// nothing, so no fuse is dropped and none is shared between two fields.
static void check_every_fuse_is_kept(const Layout& d, Mach5Family family, std::mt19937& random)
{
    FuseImage image;
    image.fuses.resize(d.fuse_count());
    image.electrical.resize(d.electrical_count(family));
    for (int pattern = 0; pattern < 3; ++pattern) {
        for (auto* bits : {&image.fuses, &image.electrical})
            for (auto& bit : *bits)
                bit = pattern == 2 ? std::uint8_t(random() & 1) : std::uint8_t(pattern);
        const auto again = encode_mach5(d, family, decode_mach5(d, family, image));
        CHECK(again.fuses == image.fuses && again.electrical == image.electrical);
    }
}

static void check_macrocell_word()
{
    const auto& d = device_layout("MACH128100");
    struct Field
    {
        std::uint8_t Mach5MacrocellWord::* member;
        unsigned first, width;
    };
    const Field fields[] = {
        {&Mach5MacrocellWord::xor_term, 0, 1},      {&Mach5MacrocellWord::polarity, 1, 1},
        {&Mach5MacrocellWord::steer, 2, 3},         {&Mach5MacrocellWord::clock, 5, 2},
        {&Mach5MacrocellWord::output_enable, 7, 2}, {&Mach5MacrocellWord::set_reset, 9, 2},
        {&Mach5MacrocellWord::preset, 11, 1},
    };
    for (unsigned cell : {0u, 9u, 15u}) {
        const std::size_t word = block_base + 4864 + 12 * cell;
        for (const auto& field : fields) {
            for (unsigned value = 0; value < 1u << field.width; ++value) {
                auto physical                                              = empty_mach5(d);
                physical.blocks[test_block].macrocells[cell].*field.member = std::uint8_t(value);
                const auto image                                           = encode_mach5(d, Mach5Family::M5, physical);
                CHECK(programmed(image) == zeros(word + field.first, field.width, value));
                CHECK(charged(image).empty());
                const auto decoded = decode_mach5(d, Mach5Family::M5, image);
                CHECK(decoded.blocks[test_block].macrocells[cell].*field.member == value);
            }
            auto physical                                              = empty_mach5(d);
            physical.blocks[test_block].macrocells[cell].*field.member = std::uint8_t(1u << field.width);
            rejects([&] { encode_mach5(d, Mach5Family::M5, physical); });
        }
    }
    // The whole word of a register: reset by RI1, clock line 2, output
    // enabled by OE0, true output, its cluster steered to macrocell 10.
    auto physical              = empty_mach5(d);
    auto& cell                 = physical.blocks[test_block].macrocells[9];
    cell.polarity              = 0;
    cell.steer                 = 2;
    cell.clock                 = 2;
    cell.output_enable         = 1;
    cell.set_reset             = 1;
    cell.preset                = 0;
    const auto image           = encode_mach5(d, Mach5Family::M5, physical);
    const std::string expected = "100100110100";
    for (unsigned bit = 0; bit < 12; ++bit)
        CHECK(image.fuses[block_base + 4864 + 12 * 9 + bit] == expected[bit] - '0');
}

static void check_block_word()
{
    const auto& d          = device_layout("MACH128100");
    const std::size_t word = block_base + 5056;
    const auto encoded     = [&](const Physical& physical) { return encode_mach5(d, Mach5Family::M5, physical); };
    const auto decoded     = [&](const FuseImage& image) {
        return decode_mach5(d, Mach5Family::M5, image).blocks[test_block].word;
    };
    struct Field
    {
        std::uint8_t Mach5BlockWord::* member;
        unsigned fuse;
    };
    const Field fields[] = {
        {&Mach5BlockWord::clock0_enable, 8}, {&Mach5BlockWord::clock0_polarity, 9}, {&Mach5BlockWord::clock23_mode, 10},
        {&Mach5BlockWord::ri1_polarity, 11}, {&Mach5BlockWord::ri2_polarity, 12},
    };
    for (const auto& field : fields) {
        auto physical                                  = empty_mach5(d);
        physical.blocks[test_block].word.*field.member = 0;
        const auto image                               = encoded(physical);
        CHECK(programmed(image) == Fuses{word + field.fuse});
        CHECK(decoded(image).*field.member == 0);
        physical.blocks[test_block].word.*field.member = 1;
        CHECK(programmed(encoded(physical)).empty());
        physical.blocks[test_block].word.*field.member = 2;
        rejects([&] { encoded(physical); });
    }
    for (unsigned mux = 0; mux < 2; ++mux) {
        auto physical                                   = empty_mach5(d);
        physical.blocks[test_block].word.input_mux[mux] = 0;
        const auto image                                = encoded(physical);
        CHECK(programmed(image) == Fuses{word + mux});
        CHECK(decoded(image).input_mux[mux] == 0 && decoded(image).input_mux[1 - mux] == 1);
        physical.blocks[test_block].word.input_mux[mux] = 2;
        rejects([&] { encoded(physical); });
    }
    // A selector holds 3 minus the number of its clock pin, so an erased
    // selector is clock pin 0.
    for (unsigned selector = 0; selector < 3; ++selector) {
        for (unsigned pin = 0; pin < 4; ++pin) {
            auto physical                                        = empty_mach5(d);
            physical.blocks[test_block].word.pin_clock[selector] = std::uint8_t(pin);
            const auto image                                     = encoded(physical);
            CHECK(programmed(image) == zeros(word + 2 + 2 * selector, 2, 3 - pin));
            CHECK(decoded(image).pin_clock[selector] == pin);
        }
        auto physical                                        = empty_mach5(d);
        physical.blocks[test_block].word.pin_clock[selector] = 4;
        rejects([&] { encoded(physical); });
    }
    // Clock pin 1 behind line 0, pin 2 behind line 1, pin 3 behind lines 2
    // and 3; line 0 falling; RI2 complemented.
    auto physical              = empty_mach5(d);
    auto& block                = physical.blocks[test_block].word;
    block.pin_clock            = {1, 2, 3};
    block.clock0_polarity      = 0;
    block.ri2_polarity         = 0;
    const auto image           = encoded(physical);
    const std::string expected = "1101100010110";
    for (unsigned bit = 0; bit < 13; ++bit)
        CHECK(image.fuses[word + bit] == expected[bit] - '0');
}

static void check_array_fields()
{
    const auto& d      = device_layout("MACH128100");
    const auto encoded = [&](const Physical& physical) { return encode_mach5(d, Mach5Family::M5, physical); };
    const auto decoded = [&](const FuseImage& image) { return decode_mach5(d, Mach5Family::M5, image); };

    // Level 1: two bits of the select in row 0, the third and the spare fuse
    // in row 1.
    for (unsigned input : {0u, 13u, 31u})
        for (unsigned select = 0; select < 8; ++select) {
            auto physical                                     = empty_mach5(d);
            physical.blocks[test_block].level1_selects[input] = std::uint8_t(select);
            auto expected                                     = zeros(block_base + 2 * input, 2, select);
            if (!(select & 4))
                expected.push_back(block_base + 64 + 2 * input);
            const auto image = encoded(physical);
            CHECK(programmed(image) == expected);
            CHECK(decoded(image).blocks[test_block].level1_selects[input] == select);
        }
    {
        auto physical                                 = empty_mach5(d);
        physical.blocks[test_block].level1_spares[13] = 0;
        const auto image                              = encoded(physical);
        CHECK(programmed(image) == Fuses{block_base + 64 + 2 * 13 + 1});
        CHECK(decoded(image).blocks[test_block].level1_spares[13] == 0);
        physical.blocks[test_block].level1_spares[13] = 2;
        rejects([&] { encoded(physical); });
        physical                                       = empty_mach5(d);
        physical.blocks[test_block].level1_selects[13] = 8;
        rejects([&] { encoded(physical); });
    }
    // Level 2: row 2, two fuses for each source element.
    for (unsigned element : {0u, 15u, 16u, 31u})
        for (unsigned select = 0; select < 4; ++select) {
            auto physical                                       = empty_mach5(d);
            physical.blocks[test_block].level2_selects[element] = std::uint8_t(select);
            const auto image                                    = encoded(physical);
            CHECK(programmed(image) == zeros(block_base + 128 + 2 * element, 2, select));
            CHECK(decoded(image).blocks[test_block].level2_selects[element] == select);
        }
    {
        auto physical                                 = empty_mach5(d);
        physical.blocks[test_block].level2_selects[7] = 4;
        rejects([&] { encoded(physical); });
    }
    // Product terms: the control terms in rows 3 to 11, cluster c term k in
    // row 12 + 4c + k. A fuse at 0 connects a literal: the true one in
    // column 2i, the complement in column 2i + 1.
    struct Row
    {
        bool cluster;
        unsigned term, row;
    };
    const Row rows[] = {
        {false, unsigned(Mach5Control::OE0), 3},
        {false, unsigned(Mach5Control::RI2), 7},
        {false, unsigned(Mach5Control::CK3), 11},
        {true, 0, 12},
        {true, 4 * 3 + 2, 26},
        {true, 4 * 15 + 3, 75},
    };
    for (const auto& row : rows)
        for (unsigned input : {0u, 7u, 31u}) {
            const std::size_t column = block_base + 64 * row.row + 2 * input;
            const auto term          = [&](Physical& physical) -> Physical::Term& {
                auto& block = physical.blocks[test_block];
                return row.cluster ? block.cluster_terms[row.term] : block.control_terms[row.term];
            };
            const std::pair<Literal, Fuses> literals[] = {
                {Literal::Positive, {column}},
                {Literal::Negative, {column + 1}},
                {Literal::Contradiction, {column, column + 1}},
                {Literal::DontCare, {}},
            };
            for (const auto& literal : literals) {
                auto physical         = empty_mach5(d);
                term(physical)[input] = literal.first;
                const auto image      = encoded(physical);
                CHECK(programmed(image) == literal.second);
                auto back = decoded(image);
                CHECK(term(back)[input] == literal.first);
            }
            auto physical         = empty_mach5(d);
            term(physical)[input] = static_cast<Literal>(4);
            rejects([&] { encoded(physical); });
        }
    // The clock selects follow the last block; the level-3 fuses follow
    // them, the selects of all segments before the directions.
    for (unsigned clock = 0; clock < 4; ++clock) {
        for (unsigned select = 0; select < 4; ++select) {
            auto physical                 = empty_mach5(d);
            physical.clock_selects[clock] = std::uint8_t(select);
            const auto image              = encoded(physical);
            CHECK(programmed(image) == zeros(global_base + 2 * clock, 2, select));
            CHECK(decoded(image).clock_selects[clock] == select);
        }
        auto physical                 = empty_mach5(d);
        physical.clock_selects[clock] = 4;
        rejects([&] { encoded(physical); });
    }
    for (unsigned segment = 0; segment < d.segments; ++segment)
        for (unsigned line : {0u, 31u, 32u, 127u}) {
            const std::size_t index = d.lines * segment + line;
            for (unsigned select = 0; select < 4; ++select) {
                auto physical                  = empty_mach5(d);
                physical.level3_selects[index] = std::uint8_t(select);
                Fuses expected;
                for (unsigned bit = 0; bit < 2; ++bit)
                    if (!(select >> bit & 1))
                        expected.push_back(d.level3_select_address(segment, line, bit));
                const auto image = encoded(physical);
                CHECK(programmed(image) == expected);
                CHECK(decoded(image).level3_selects[index] == select);
            }
            auto physical                  = empty_mach5(d);
            physical.level3_listens[index] = 0;
            const auto image               = encoded(physical);
            CHECK(programmed(image) == Fuses{global_base + 8 + 2 * 128 * d.segments + 128 * segment + line});
            CHECK(decoded(image).level3_listens[index] == 0);
            physical.level3_listens[index] = 2;
            rejects([&] { encoded(physical); });
            physical                       = empty_mach5(d);
            physical.level3_selects[index] = 4;
            rejects([&] { encoded(physical); });
        }
    // Segment 1, line 37 of 128: its select lies in the second quarter of
    // the segment's lines, the low bits of a quarter before its high bits.
    {
        auto physical                     = empty_mach5(d);
        physical.level3_selects[128 + 37] = 0;
        const std::size_t quarter         = global_base + 8 + 2 * 128 + 64;
        CHECK(programmed(encoded(physical)) == (Fuses{quarter + 5, quarter + 32 + 5}));
    }
}

static void check_electrical_fields()
{
    const auto& d = device_layout("MACH128100");
    // The E field begins with the last block. Each block has two power
    // fuses and then the slew fuses of macrocells 15 to 0; block 5 of 8 is
    // the third.
    const std::size_t block = 18 * 2;
    // The two power fuses hold 0 for low, 1 for medium low, 2 for medium
    // high and 3 for high, the first fuse lowest. M5 parts on the dies with
    // fewer than five segments exchange the two middle codes: the die of
    // 256 macrocells does, the die of 320 does not.
    struct Level
    {
        const char* device;
        Mach5Family family;
        Mach5Power power;
        std::vector<unsigned> fuses;  // of the two power fuses
    };
    const Level levels[] = {
        {"MACH128100", Mach5Family::M5, Mach5Power::Low, {}},
        {"MACH128100", Mach5Family::M5, Mach5Power::MediumLow, {1}},
        {"MACH128100", Mach5Family::M5, Mach5Power::MediumHigh, {0}},
        {"MACH128100", Mach5Family::M5, Mach5Power::High, {0, 1}},
        {"MACH128100", Mach5Family::M5A, Mach5Power::Low, {}},
        {"MACH128100", Mach5Family::M5A, Mach5Power::MediumLow, {0}},
        {"MACH128100", Mach5Family::M5A, Mach5Power::MediumHigh, {1}},
        {"MACH128100", Mach5Family::M5A, Mach5Power::High, {0, 1}},
        {"MACH128100", Mach5Family::M5LV, Mach5Power::Low, {}},
        {"MACH128100", Mach5Family::M5LV, Mach5Power::MediumLow, {0}},
        {"MACH128100", Mach5Family::M5LV, Mach5Power::MediumHigh, {1}},
        {"MACH128100", Mach5Family::M5LV, Mach5Power::High, {0, 1}},
        {"MACH256208", Mach5Family::M5, Mach5Power::MediumLow, {1}},
        {"MACH256208", Mach5Family::M5, Mach5Power::MediumHigh, {0}},
        {"MACH256208", Mach5Family::M5A, Mach5Power::MediumLow, {0}},
        {"MACH256208", Mach5Family::M5LV, Mach5Power::MediumHigh, {1}},
        {"MACH320208", Mach5Family::M5, Mach5Power::Low, {}},
        {"MACH320208", Mach5Family::M5, Mach5Power::MediumLow, {0}},
        {"MACH320208", Mach5Family::M5, Mach5Power::MediumHigh, {1}},
        {"MACH320208", Mach5Family::M5, Mach5Power::High, {0, 1}},
        {"MACH320208", Mach5Family::M5A, Mach5Power::MediumLow, {0}},
        {"MACH320208", Mach5Family::M5LV, Mach5Power::MediumHigh, {1}},
        {"MACH384208", Mach5Family::M5, Mach5Power::MediumHigh, {1}},
        {"MACH512352", Mach5Family::M5, Mach5Power::MediumLow, {0}},
    };
    for (const auto& level : levels) {
        const auto& die                   = device_layout(level.device);
        const std::size_t first           = 18 * std::size_t(die.blocks() - 1 - test_block);
        auto physical                     = empty_mach5(die);
        physical.blocks[test_block].power = level.power;
        const auto image                  = encode_mach5(die, level.family, physical);
        Fuses expected;
        for (auto fuse : level.fuses)
            expected.push_back(first + fuse);
        CHECK(charged(image) == expected && programmed(image).empty());
        CHECK(decode_mach5(die, level.family, image).blocks[test_block].power == level.power);
    }
    {
        // tests/mach5-reference/MACH320208/fp01.JED, an M5-320/160-7HC fit
        // whose constraint asked for medium high power: these are the
        // electrical fuses at 1 in that file. Its one used block, 1A, is at
        // medium high power with five fast outputs; the others are at low
        // power. Read with the exchanged codes it would be at medium low.
        const auto& die = device_layout("MACH320208");
        auto image      = encode_mach5(die, Mach5Family::M5, empty_mach5(die));
        for (std::size_t fuse : {271, 276, 278, 282, 284, 286, 360})
            image.electrical[fuse] = 1;
        const auto decoded = decode_mach5(die, Mach5Family::M5, image);
        for (unsigned b = 0; b < die.blocks(); ++b)
            CHECK(decoded.blocks[b].power == (b == 4 ? Mach5Power::MediumHigh : Mach5Power::Low));
        for (unsigned cell = 0; cell < 16; ++cell)
            CHECK(decoded.blocks[4].fast_slew[cell] ==
                  (cell == 1 || cell == 3 || cell == 5 || cell == 9 || cell == 11));
        CHECK(decoded.turbo == 1);
    }
    for (auto family : {Mach5Family::M5, Mach5Family::M5A, Mach5Family::M5LV}) {
        for (unsigned cell = 0; cell < 16; ++cell) {
            auto physical                               = empty_mach5(d);
            physical.blocks[test_block].fast_slew[cell] = 1;
            const auto image                            = encode_mach5(d, family, physical);
            CHECK(charged(image) == Fuses{block + 2 + 15 - cell});
            CHECK(decode_mach5(d, family, image).blocks[test_block].fast_slew[cell] == 1);
        }
        auto physical  = empty_mach5(d);
        physical.turbo = 1;
        auto image     = encode_mach5(d, family, physical);
        CHECK(charged(image) == Fuses{18 * 8});
        CHECK(decode_mach5(d, family, image).turbo == 1);
        physical.turbo = 2;
        rejects([&] { encode_mach5(d, family, physical); });
        physical                                 = empty_mach5(d);
        physical.blocks[test_block].fast_slew[3] = 2;
        rejects([&] { encode_mach5(d, family, physical); });
        // Only M5A parts have the pull-up fuse, after the turbo fuse.
        physical         = empty_mach5(d);
        physical.pull_up = 1;
        if (family == Mach5Family::M5A) {
            image = encode_mach5(d, family, physical);
            CHECK(image.electrical.size() == 18 * 8 + 2);
            CHECK(charged(image) == Fuses{18 * 8 + 1});
            CHECK(decode_mach5(d, family, image).pull_up == 1);
            physical.pull_up = 2;
            rejects([&] { encode_mach5(d, family, physical); });
        } else {
            rejects([&] { encode_mach5(d, family, physical); });
            CHECK(encode_mach5(d, family, empty_mach5(d)).electrical.size() == 18 * 8 + 1);
        }
    }
}

static void check_dimensions()
{
    const auto& d     = device_layout("MACH128100");
    const auto& other = device_layout("MACH256208");
    rejects([&] { encode_mach5(d, Mach5Family::M5, empty_mach5(other)); });
    rejects([&] { encode_mach5(d, Mach5Family::M5, Physical{}); });
    auto physical = empty_mach5(d);
    physical.level3_selects.pop_back();
    rejects([&] { encode_mach5(d, Mach5Family::M5, physical); });
    physical = empty_mach5(d);
    physical.level3_listens.push_back(1);
    rejects([&] { encode_mach5(d, Mach5Family::M5, physical); });

    const auto image = encode_mach5(d, Mach5Family::M5A, empty_mach5(d));
    // An M5A image has one electrical fuse more than the other families.
    rejects([&] { decode_mach5(d, Mach5Family::M5, image); });
    rejects([&] { decode_mach5(other, Mach5Family::M5A, image); });
    auto invalid     = image;
    invalid.fuses[5] = 2;
    rejects([&] { decode_mach5(d, Mach5Family::M5A, invalid); });
    invalid               = image;
    invalid.electrical[5] = 2;
    rejects([&] { decode_mach5(d, Mach5Family::M5A, invalid); });
}

static std::size_t count(const std::string& text, const std::string& part)
{
    std::size_t result = 0;
    for (auto at = text.find(part); at != std::string::npos; at = text.find(part, at + 1))
        ++result;
    return result;
}

// The JEDEC form, part by part, on made-up devices.
static void check_jedec_form()
{
    const auto& d                             = device_layout("MACH128100");
    auto physical                             = empty_mach5(d);
    physical.blocks[7].power                  = Mach5Power::High;
    physical.blocks[7].fast_slew[0]           = 1;
    physical.blocks[0].fast_slew[15]          = 1;
    physical.turbo                            = 1;
    physical.pull_up                          = 1;
    physical.blocks[0].macrocells[0].polarity = 0;
    physical.blocks[7].word.ri2_polarity      = 0;
    physical.clock_selects[0]                 = 2;
    auto image                                = encode_mach5(d, Mach5Family::M5A, physical, "DESIGN");
    image.device_label                        = "M5A-128/68-5YC";
    image.pin_signals.resize(d.pins + 1);
    image.node_signals.resize(16 * d.blocks());
    // Pins 38 and 37 are pads 2 and 3 of block 4, pin 13 is CLOCK0.
    image.pin_signals[37]          = "c";
    image.pin_signals[38]          = "y3";
    image.pin_signals[13]          = "clk";
    image.node_signals[16 * 4 + 2] = "y3-int";
    image.node_signals[16 * 1 + 9] = "n";
    const auto text                = serialize_jedec(image);
    const std::string head =
        "\x02MACH128100\r\nDESIGN*\r\n"
        "NOTE DEVICE AMD M5A-128/68-5YC *\r\n"
        "NOTE         Pin Assignments        *\r\n"
        "NOTE NODES     n : S0BbM9    *\r\n"
        "NOTE NODES     y3-int : S1BaM2    *\r\n"
        "NOTE PINS     y3 : 38*\r\n"
        "NOTE PINS     c : 37*\r\n"
        "NOTE PINS     clk : 13*\r\n"
        "QP100*\r\nQF41328*\r\nF0*\r\n"
        "L00000 " +
        std::string(64, '1') + "*\r\nL00064 ";
    CHECK(text.compare(0, head.size(), head) == 0);
    // A block has 76 rows, 16 macrocell words and its block word; the
    // clock selects have a line, and level 3 has lines of 64 fuses.
    CHECK(count(text, "\r\nL") == 8 * (76 + 16 + 1) + 1 + 3 * 128 * 2 / 64);
    CHECK(text.find("\r\nL04864 101111111111*\r\nL04876 111111111111*\r\n") != std::string::npos);
    CHECK(text.find("\r\nL40539 1111111111110*\r\nL40552 01111111*\r\nL40560 " + std::string(64, '1') + "*\r\n") !=
          std::string::npos);
    std::string electrical = "E11\r\n 0000000000000001\r\n";
    for (int block = 6; block >= 1; --block)
        electrical += " 00\r\n 0000000000000000\r\n";
    electrical += " 00\r\n 1000000000000000\r\n 11*\r\n";
    const auto tail = text.substr(text.find("\r\nE") + 2);
    CHECK(tail.compare(0, electrical.size(), electrical) == 0);
    char checksum[16];
    std::snprintf(checksum, sizeof checksum, "C%04X*\r\n", unsigned(fuse_checksum(image)));
    CHECK(tail.substr(electrical.size(), 16) == std::string(checksum) + "UA--*\r\n\x03");
    CHECK(tail.size() == electrical.size() + 16 + 4 + 2);

    auto signed_image      = image;
    signed_image.user_text = "REV7";
    CHECK(serialize_jedec(signed_image).find("*\r\nUAREV7*\r\n\x03") != std::string::npos);

    // The other families have no pull-up fuse in the last row.
    physical.pull_up         = 0;
    auto low_voltage         = encode_mach5(d, Mach5Family::M5LV, physical, "DESIGN");
    low_voltage.device_label = "M5LV-128/68-5YC";
    CHECK(serialize_jedec(low_voltage).find("\r\n 00\r\n 1000000000000000\r\n 1*\r\nC") != std::string::npos);

    // The file names the part, and the part must be one of the device and
    // of the family whose electrical fuses the image holds.
    auto invalid = image;
    invalid.device_label.clear();
    rejects([&] { serialize_jedec(invalid); });
    invalid.device_label = "MACH128100";
    rejects([&] { serialize_jedec(invalid); });
    invalid.device_label = "M5A-128/120-5YC";
    rejects([&] { serialize_jedec(invalid); });
    invalid.device_label = "M5-128/68-10YC";
    rejects([&] { serialize_jedec(invalid); });
    // The form has no record for these.
    invalid          = image;
    invalid.security = 1;
    rejects([&] { serialize_jedec(invalid); });
    invalid           = image;
    invalid.user_code = {1, 0};
    rejects([&] { serialize_jedec(invalid); });
    invalid                  = image;
    invalid.has_test_vectors = true;
    rejects([&] { serialize_jedec(invalid); });
    invalid           = image;
    invalid.user_text = "A*";
    rejects([&] { serialize_jedec(invalid); });
    // Pin 14 is a supply pin; pin 101 and macrocell 128 do not exist.
    invalid                 = image;
    invalid.pin_signals[14] = "x";
    rejects([&] { serialize_jedec(invalid); });
    invalid = image;
    invalid.pin_signals.resize(102);
    invalid.pin_signals[101] = "x";
    rejects([&] { serialize_jedec(invalid); });
    invalid                = image;
    invalid.pin_signals[0] = "x";
    rejects([&] { serialize_jedec(invalid); });
    invalid = image;
    invalid.node_signals.resize(129);
    invalid.node_signals[128] = "x";
    rejects([&] { serialize_jedec(invalid); });
    invalid                 = image;
    invalid.pin_signals[38] = "a*b";
    rejects([&] { serialize_jedec(invalid); });

    // Dies of 100000 fuses and more write six address digits on every
    // line. The level-3 fuses of the 320-macrocell die end in a short line.
    const auto& large        = device_layout("MACH320256");
    auto large_image         = encode_mach5(large, Mach5Family::M5LV, empty_mach5(large), "DESIGN");
    large_image.device_label = "M5LV-320/192-7AC";
    large_image.pin_signals.resize(large.pins + 1);
    // The package bonds out 192 of the 320 pads.
    unsigned pad = 0;
    while (!large.pad_pin(0, pad))
        ++pad;
    const unsigned ball           = large.pad_pin(0, pad);
    large_image.pin_signals[ball] = "a";
    const auto large_text         = serialize_jedec(large_image);
    CHECK(large_text.find("NOTE PINS     a : " + large.pin_name(ball) +
                          "*\r\nQP256*\r\nQF103668*\r\nF0*\r\nL000000 1") != std::string::npos);
    CHECK(count(large_text, "\r\nL") == 20 * 93 + 1 + 36);
    CHECK(large_text.find("\r\nL101380 11111111*\r\nL101388 ") != std::string::npos);
    CHECK(large_text.find("\r\nL103628 " + std::string(40, '1') + "*\r\nE00\r\n") != std::string::npos);
    CHECK(large.ball_grid && large.pin_name(ball) != std::to_string(ball));
}

int main()
{
    try {
        std::mt19937 random(5);
        for (const auto& name : mach5_device_names()) {
            const auto& d = mach5_device_layout(name);
            for (auto family : {Mach5Family::M5, Mach5Family::M5A, Mach5Family::M5LV}) {
                check_erased_device(d, family);
                check_every_fuse_is_kept(d, family, random);
            }
        }
        check_macrocell_word();
        check_block_word();
        check_array_fields();
        check_electrical_fields();
        check_dimensions();
        check_jedec_form();
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
    return 0;
}
