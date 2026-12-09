#pragma once
#include "fitter.hpp"
#include "frontend.hpp"
#include "jedec.hpp"
#include <string>

namespace machxl {
// Fits a design to a MACH 5 part from its fitter PLA and a placement that
// states every choice of the fit. `design.device` names the part as
// mach5_select() reads it; `fitting.supplied_pla` is the logic and
// `fitting.saved_placement` the placement, in the records the README
// describes: the place of every signal, the route of every array input, the
// row of every product term and the control term of every clock, set, reset
// and output enable. The select codes, literal fuses and word fields come
// from the tables of the device. Resources that no logic uses are filled the
// way DesignDirect's fitter fills them.
//
// Throws LogicError when the placement is missing, when it leaves a choice
// open, and when it contradicts the device or itself: a line that a mux
// does not offer, two signals on one resource, a term in a row that holds
// another.
FuseImage fit_mach5_placed(const Design& design, const FitterOptions& fitting);
}  // namespace machxl
