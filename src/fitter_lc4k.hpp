#pragma once
#include "jedec.hpp"
#include "lc4k_design.hpp"
#include "lc4k_timing.hpp"
#include <string>

namespace machxl {
namespace lc4k {
struct FitOptions
{
    // Spread the logic over the GLBs instead of filling as few as it needs.
    bool spread = false;
    // Registers that only sample a pin use the input register of its I/O
    // cell, where the pin is fixed (-t: off).
    bool input_registers = true;
    // Zero hold time for the input registers (-sh): tINDIO more delay.
    bool zero_hold = false;
    // Timing-driven fitting: besides the fit for density, fit for speed
    // (outputs on the 5-PT fast path and in the macrocells of their I/O
    // cells) and keep that fit when its longest path at `speed` is
    // shorter (or as long, with shorter paths elsewhere) and it takes no
    // more macrocells, product terms or GLB inputs.
    bool timing_driven = true;
    // For speed above all (-str timing_driven SPEED): the fit for speed
    // may also take more GLB inputs, and more GLBs, than the fit for
    // density, as long as the part has room. Without it the fitter takes
    // them only when the design has timing targets that the fits within
    // the resources of the fit for density miss.
    bool speed_first        = false;
    const SpeedGrade* speed = nullptr;
};

// What a fit uses, for the report and for comparisons.
struct FitStats
{
    int macrocells    = 0;  // macrocells with logic
    int nodes         = 0;  // of them buried nodes the fit added
    int logic_terms   = 0;  // product terms of the logic: sums and XOR terms
    int control_terms = 0;  // clock, clock enable, init, async and OE terms of macrocells
    int shared_terms  = 0;  // shared clock and init terms of GLBs
    int product_terms = 0;  // product terms programmed, all GLBs
    int glbs          = 0;  // GLBs with logic
    int glb_inputs    = 0;  // GLB inputs in use, all GLBs
    int wide          = 0;  // allocators steered on to another macrocell
    int fast_paths    = 0;  // outputs on the 5-PT fast path
    bool for_speed    = false;  // the fit for speed was kept (timing-driven fitting)
};

struct FitResult
{
    FuseImage image;
    std::string report;
    FitStats stats;
    Netlist netlist;  // the fitted design, for its timing
};

// Fits a design to an ispMACH 4000 part: partitions the macrocells over
// the GLBs, places them and the pins, steers the product term clusters,
// routes the GLB inputs and writes the fuse map. Throws LogicError when
// the design does not fit or uses what the part does not have.
FitResult fit(const Design& design, const Part& part, const FitOptions& options = {});

// The JEDEC text of a fit.
std::string jedec_text(const FuseImage& image, unsigned row_width);
}  // namespace lc4k
}  // namespace machxl
