#pragma once
#include "fitter.hpp"
#include "frontend.hpp"
#include "jedec.hpp"
#include <string>

namespace machxl {
// Fits a design to a MACH 5 part from its fitter PLA and, if there is one,
// a placement. `design.device` names the part as mach5_select() reads it;
// `fitting.supplied_pla` is the logic and `fitting.saved_placement` the
// placement, in the records the README describes: the place of a signal,
// the route of an array input, the row of a product term and the control
// term of a clock, set, reset and output enable. What the placement leaves
// out, the fit chooses: the places of the signals
// (fitter_mach5_place.hpp), the clusters and rows, the control terms and
// the clock lines (fitter_mach5_alloc.hpp), then the routes
// (fitter_mach5_route.hpp). A placement that the router refuses is changed
// in the blocks that the router names, or replaced by the next one of the
// placer. `fitting.used_placement` receives the placement with these
// choices. A T register becomes a D register whose XOR term reads its own
// output. The select codes, literal fuses and word fields come from the
// tables of the device. Resources that no logic uses are filled the way
// DesignDirect's fitter fills them.
//
// Throws LogicError when the design cannot be placed or routed, when the
// placement states a group of records in part or states records that
// depend on a place it leaves open, when a block or the routing cannot
// hold the logic, and when the placement contradicts the device or itself:
// a line that a mux does not offer, two signals on one resource, a term in
// a row that holds another.
FuseImage fit_mach5_placed(const Design& design, const FitterOptions& fitting);
}  // namespace machxl
