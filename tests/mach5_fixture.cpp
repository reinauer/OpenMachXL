// Decodes the fuses of a MACH 5 device into fields, encodes the fields again
// and prints the JEDEC file of the result.
//
// usage: mach5_fixture FUSES ELECTRICAL PART PLACEMENT
//
// FUSES and ELECTRICAL hold one byte for each fuse. PART is the ordering part
// number. PLACEMENT names the signals of the file's notes, one on each line:
// `pin NAME SIGNAL` for a pin or ball, `node NUMBER SIGNAL` for macrocell
// NUMBER, counted through the blocks.
#include "binary_stdio.hpp"
#include "device_mach5.hpp"

#include <fstream>
#include <iostream>
#include <iterator>
#include <sstream>
#include <stdexcept>

static std::vector<std::uint8_t> read_bits(const char* path)
{
    std::ifstream input(path, std::ios::binary);
    if (!input)
        throw std::runtime_error("Cannot open test bit vector");
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}

int main(int argc, char** argv)
{
    using namespace machxl;
    use_binary_stdio();
    if (argc != 5)
        return 2;
    try {
        const std::string number = argv[3];
        const auto* part         = mach5_find_part(number);
        if (!part)
            throw std::runtime_error("Unknown MACH 5 part " + number);
        const auto& layout = mach5_device_layout(part->device);
        FuseImage reference;
        reference.fuses      = read_bits(argv[1]);
        reference.electrical = read_bits(argv[2]);
        const auto physical  = decode_mach5(layout, part->family, reference);
        auto image           = encode_mach5(layout, part->family, physical, "ROUNDTRIP");
        if (image.fuses != reference.fuses || image.electrical != reference.electrical)
            throw std::runtime_error("The decoded fields encode to other fuses");
        image.device_label = number;
        image.pin_signals.resize(layout.pins + 1);
        image.node_signals.resize(std::size_t(Mach5DeviceLayout::cells_per_block) * layout.blocks());
        std::ifstream placement(argv[4]);
        if (!placement)
            throw std::runtime_error("Cannot open placement");
        std::string line;
        while (std::getline(placement, line)) {
            std::istringstream fields(line);
            std::string kind, place, signal;
            if (!(fields >> kind >> place >> signal))
                throw std::runtime_error("Malformed placement line");
            if (kind == "pin") {
                const unsigned pin = layout.pin_number(place);
                if (!pin)
                    throw std::runtime_error("Unknown pin " + place);
                image.pin_signals[pin] = signal;
            } else if (kind == "node") {
                image.node_signals.at(std::stoul(place)) = signal;
            } else {
                throw std::runtime_error("Malformed placement line");
            }
        }
        std::cout << serialize_jedec(image);
        return 0;
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
