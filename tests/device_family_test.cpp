#include "device_family.hpp"
#include <algorithm>
#include <fstream>
#include <iostream>
#include <map>
#include <regex>
#include <sstream>
#include <stdexcept>
using namespace machxl;
static void check(bool ok, const char* message) { if (!ok) throw std::runtime_error(message); }
static FuseImage read_reference(const std::string& path) {
    std::ifstream in(path);check(bool(in),"missing device reference");
    std::string text{std::istreambuf_iterator<char>(in),{}};
    FuseImage image; std::smatch m;
    check(std::regex_search(text,m,std::regex("\\x02(MACH[0-9]+)")),"missing device header");image.device=m[1];
    check(std::regex_search(text,m,std::regex("QP([0-9]+)")),"missing QP");image.pin_count=std::stoul(m[1]);
    check(std::regex_search(text,m,std::regex("QF([0-9]+)")),"missing QF");image.fuses.resize(std::stoul(m[1]));
    std::regex rows("L([0-9]+)[ \r\n]+([01 \r\n]+)\\*");
    for(auto it=std::sregex_iterator(text.begin(),text.end(),rows);it!=std::sregex_iterator();++it) {
        auto address=std::stoul((*it)[1]);for(char bit:(*it)[2].str()) if(bit=='0'||bit=='1') image.fuses.at(address++)=bit-'0';
    }
    if(std::regex_search(text,m,std::regex("[\\r\\n]E([01\\r\\n ]+)\\*")))
        for(char bit:m[1].str())if(bit=='0'||bit=='1')image.electrical.push_back(bit-'0');
    image.design = "FAMILY";
    const auto first_physical = std::min(text.find("NOTE  Central"), text.find("NOTE  Product"));
    auto physical = std::min(first_physical, text.find("NOTE  BLOCK"));
    physical = std::min(physical, text.find("NOTE  Interleaved"));
    std::regex note("NOTE ([^*]+)\\*");
    const auto prefix = text.substr(0, physical);
    for(auto it=std::sregex_iterator(prefix.begin(),prefix.end(),note);it!=std::sregex_iterator();++it) image.notes.push_back((*it)[1]);
    if(std::regex_search(text,m,std::regex("[\\r\\n]U([01]+)\\*")))
        for(char bit:m[1].str()) image.user_code.push_back(bit-'0');
    return image;
}
int main(int argc,char**argv) {
    check(mach_device_layout("MACH465").clock_pins==std::vector<unsigned>({187,74,83,178}),"MACH465 hardware clock order");
    check(argc==2,"expected fixture directory");
    for(const auto& name:mach_device_codec_names()) {
        const auto& d=mach_device_layout(name);
        if(d.oe_constraint_count>0) {
            check(d.oe_constraint_indices.size()==d.blocks,"missing DEV constraint selector");
            for(auto index:d.oe_constraint_indices)
                check(index>=0&&index<d.oe_constraint_count,"DEV constraint selector outside table");
        } else check(d.oe_constraint_indices.empty(),"disabled DEV constraints have selectors");
        std::vector<unsigned> visits(d.fuse_count);
        auto mark=[&](std::size_t at){check(at<visits.size(),"physical address outside device");++visits[at];};
        for(unsigned b=0;b<d.blocks;++b) {
            for(unsigned m=0;m<d.muxes;++m)for(auto a:d.mux_addresses(b,m))mark(a);
            for(unsigned r=0;r<d.rows;++r)for(unsigned m=0;m<d.muxes;++m){auto a=d.product_address(b,r,m);mark(a);mark(a+1);}
            if (d.one_hot)
                for (unsigned bit = 0; bit < 4; ++bit)
                    mark(d.block_control_bit(b, bit));
            for(unsigned c=0;c<d.cells;++c)for(unsigned bit=0;bit<d.macrocell_width(c);++bit)mark(d.macrocell_address(b,c)+bit);
        }
        // Dies with explicit addresses have spare fuses, always 1: the
        // x-field columns outside the macrocell words and clock bits.
        const auto spares = std::count(visits.begin(), visits.end(), 0u);
        check(std::all_of(visits.begin(), visits.end(),
                          [&](auto n) { return n == 1 || (n == 0 && d.explicit_addresses()); }),
              "physical map has overlaps or holes");
        if (d.explicit_addresses()) {
            // Spare fuses of each die, and JEDEC sections that write every
            // fuse once and in order.
            const std::map<std::size_t, long> expected{{16160, 2372}, {30240, 4380}, {46560, 6780}, {87192, 0},
                                                       {202464, 0},   {288384, 0},   {140736, 0},
                                                       {33440, 4940}};  // the logical 64/64 device
            check(expected.count(d.fuse_count) && spares == expected.at(d.fuse_count),
                  "spare fuse count differs from the die");
            std::size_t position = 0;
            for (const auto& section : d.fuse_sections) {
                check(section.start == position, "JEDEC sections leave a gap");
                position += std::size_t(section.rows) * section.width;
            }
            check(position == d.fuse_count, "JEDEC sections differ from the fuse count");
        }
        if(d.die!=name) {
            // Lattice packages and dies: no MACHXL reference exists.
            FuseImage image;image.device=name;image.pin_count=d.pins;image.fuses.resize(d.fuse_count);
            for (std::size_t i = 0; i < image.fuses.size(); ++i)
                image.fuses[i] = visits[i] ? ((i * 0x9e37u) >> (i % 13)) & 1 : 1;
            image.electrical.resize(d.electrical_count);
            for(std::size_t i=0;i<image.electrical.size();++i)image.electrical[i]=i%3==1;
            auto encoded=encode_mach_device(d,decode_mach_device(image));
            check(encoded.fuses==image.fuses&&encoded.electrical==image.electrical,"package physical bits did not round trip");
            check(encoded.user_code.size()==32,"Lattice package without user signature");
            std::cout << name << " " << d.fuse_count << " main / " << d.electrical_count << " electrical bits ("
                      << (d.explicit_addresses() ? "rules of " : "package of ") << d.die << ")\n";
            continue;
        }
        auto original=read_reference(std::string(argv[1])+"/M"+name.substr(4)+".JED");
        auto decoded=decode_mach_device(original);
        auto encoded=encode_mach_device(d,decoded,"FAMILY");
        check(encoded.fuses==original.fuses&&encoded.electrical==original.electrical,"original physical codec round trip differs");
        encoded.dos_compatibility=true;
        encoded.notes=original.notes;
        encoded.user_code=original.user_code;
        std::ifstream reference(std::string(argv[1])+"/M"+name.substr(4)+".JED",std::ios::binary);
        std::string reference_text{std::istreambuf_iterator<char>(reference),{}};
        const auto expected=reference_text.substr(reference_text.find('\x02'));
        const auto actual=serialize_jedec(encoded);
        if(actual!=expected) {
            std::ofstream("/private/tmp/"+name+"-actual.jed",std::ios::binary)<<actual;
            std::ofstream("/private/tmp/"+name+"-expected.jed",std::ios::binary)<<expected;
            throw std::runtime_error(name+" original JEDEC record formatting differs");
        }
        // Every encoded bit is exercised independently of the original's defaults.
        for(std::size_t i=0;i<original.fuses.size();++i)original.fuses[i]=((i*0x9e37u)>>(i%13))&1;
        for(std::size_t i=0;i<original.electrical.size();++i)original.electrical[i]=i%3==1;
        encoded=encode_mach_device(d,decode_mach_device(original));
        check(encoded.fuses==original.fuses&&encoded.electrical==original.electrical,"arbitrary physical bits did not round trip");
        if(d.legacy_electrical_count) {
            original.electrical.assign(d.electrical_count,0);
            for(std::size_t i=0;i<original.electrical.size();++i)original.electrical[i]=i%5==2;
            encoded=encode_mach_device(d,decode_mach_device(original));
            check(encoded.electrical==original.electrical,"Lattice electrical bits did not round trip");
        }
        std::cout<<name<<" "<<d.fuse_count<<" main / "<<d.electrical_count<<" electrical bits\n";
    }
    // Lattice electrical fuses: zero hold time, then each block from the
    // last, its power bit and the slew bits of I/O cells 7..0; MACH 4A
    // parts end with the pull-up bit.
    check(mach_device_layout("MACH446").electrical_count==73&&mach_device_layout("MACH446").legacy_electrical_count==129,
          "MACH446 electrical forms");
    check(mach_device_layout("MACH436").electrical_count==73&&mach_device_layout("MACH447A").electrical_count==74&&
          mach_device_layout("MACH466").electrical_count==145&&mach_device_layout("MACH470A").electrical_count==146,
          "Lattice electrical counts");
    {
        const auto& d=mach_device_layout("MACH447A");
        auto p=empty_mach_device(d);
        p.global_configuration[0]=1;p.block_low_power[0]=1;p.slow_slew[0]=1;p.slow_slew[7*8+7]=1;p.pull_up=1;
        auto e=encode_mach_device(d,p).electrical;
        std::vector<std::uint8_t> expected(74);
        expected[0]=1;expected[1+9*7]=1;expected[1+9*7+8]=1;expected[2]=1;expected[73]=1;
        check(e==expected,"Lattice electrical positions");
        p.legacy_electrical=true;
        bool rejected=false;
        try{encode_mach_device(d,p);}catch(const std::invalid_argument&){rejected=true;}
        check(rejected,"per-macrocell power form outside MACH446");
    }
    check(mach_device_layout("MACH466").clock_pins==mach_device_layout("MACH465").clock_pins&&
          mach_device_layout("MACH467").clock_pins==std::vector<unsigned>({31,227,226,30}),"package clock order");
    check(mach_device_layout("MACH432").electrical_count == 34 &&
              mach_device_layout("MACH432A").electrical_count == 35 &&
              mach_device_layout("MACH463").electrical_count == 37 &&
              mach_device_layout("MACH468A").electrical_count == 38,
          "small-die electrical counts");
    // 64/32 clock bits: x bits 3, 7, 9, 11 of CSM row 0 (A, B) or 8 (C, D) of a half.
    check(mach_device_layout("MACH463").control_bit_addresses[3] == std::vector<std::size_t>({709, 713, 715, 717}) &&
              mach_device_layout("MACH463").control_bit_addresses[1][0] == 15189,
          "64/32 clock bits");
    check(mach_device_layout("MACH432").control_bit_addresses[1] == std::vector<std::size_t>({469, 473, 475, 477}),
          "32/32 clock bits");
    {
        // The logical 64/64 device: four blocks over the I/O pins of MACH447A.
        const auto& logical = mach_device_layout("MACH46464A");
        auto pins = logical.io_pins, physical = mach_device_layout("MACH447A").io_pins;
        std::sort(pins.begin(), pins.end());
        std::sort(physical.begin(), physical.end());
        check(logical.physical_device == "MACH447A" && logical.blocks == 4 && logical.slots == 13 && pins == physical &&
                  mach_device_layout("MACH46464").physical_device == "MACH447" &&
                  mach_device_layout("MACH447A").physical_device.empty(),
              "logical 64/64 device");
    }
    check(mach_package("MACH466A")=="MACH465"&&mach_package("MACH436")=="MACH435"&&mach_package("MACH447")=="MACH447",
          "package identity");
    const auto& a=mach_device_layout("MACH110");
    check(a.mux_addresses(0,8)==std::vector<std::size_t>({6438,6439}),"MACH110 mux8 shuffle");
    check(a.mux_addresses(0,18)==std::vector<std::size_t>({6432,6433,6434}),"MACH110 mux18 shuffle");
    check(a.mux_addresses(0,16).empty(),"MACH110 fixed input has fuses");
    check(a.mux_code(18,4)==7,"MACH110 slot4 encoding");
    check(mach_device_layout("MACH211").mux_code(0,11)==11,"MACH211 slot encoding");
    check(mach_device_layout("MACH210").mux_code(0,6)==8,"12-way slot encoding");
    using Clusters=std::vector<int>;
    check(mach_steering_clusters(mach_device_layout("MACH211"),5)==Clusters({5,6,7,4}),"MACH2 steering order");
    check(mach_steering_clusters(mach_device_layout("MACH211"),0)==Clusters({0,1,2}),"MACH2 steering at the block start");
    check(mach_steering_clusters(mach_device_layout("MACH435"),15)==Clusters({15,14}),"MACH4 steering at the block end");
    check(mach_steering_clusters(mach_device_layout("MACH215"),4)==Clusters({4,6,2}),"MACH215 steers between even cells");
    check(mach_steering_clusters(mach_device_layout("MACH120"),5)==Clusters({5,6,4}),"MACH120 steers across the middle");
    check(mach_steering_clusters(mach_device_layout("MACH111"),7)==Clusters({7,6}),"MACH111 does not steer across the middle");
    check(mach_steering_clusters(mach_device_layout("MACH110"),8)==Clusters({8,9}),"MACH110 does not steer across the middle");
}
