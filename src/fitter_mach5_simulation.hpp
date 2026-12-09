#pragma once

#include "frontend.hpp"
#include "jedec.hpp"
#include <string>
#include <vector>

namespace machxl {

// The simulation model of a fitted MACH 5 design: what every macrocell of
// the fit computes, for the simulator of the source's SIMULATION section.

// The logic of one fitted signal, at pin levels.
struct Mach5SimulationSignal
{
    // A function of the signal: its product terms over the inputs of the
    // PLA, and whether they cover the complement.
    struct Function
    {
        bool present  = false;
        bool inverted = false;
        std::vector<std::string> terms;
    };
    std::string name;
    bool storage = false;  // a register or a latch
    // `data` XOR `exclusive` is what the macrocell stores or drives; `clock`
    // is the clock of a register (it takes the data at the rising edge of
    // the function, and with a clock enable only if `enable` was true) or
    // the enable of a latch (open while it is true).
    Function data, exclusive, clock, enable, reset, preset, output_enable;
    // The logic that reads the signal reads its macrocell, its pad, or both.
    bool cell_read = false, pad_read = false;
};

// Fills image.simulation_model. `inputs` names the columns of the terms.
// The fit works with pin levels, the simulation with the signals as the
// source declares them: `design.declared` says which signals are active low.
// A register and a latch hold a low pin level at power-up, and so does a
// reset; a set gives a high pin level.
void build_mach5_simulation_model(FuseImage& image, const Design& design, const std::vector<std::string>& inputs,
                                  const std::vector<Mach5SimulationSignal>& signals);

}  // namespace machxl
