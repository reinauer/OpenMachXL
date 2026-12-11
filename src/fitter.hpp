#pragma once

#include "frontend.hpp"
#include "jedec.hpp"
#include "pla_text.hpp"
#include <algorithm>
#include <memory>
#include <string>
#include <vector>

namespace machxl {

struct FitterOptions
{
    bool balanced_partition         = true;
    bool spread_placement           = true;
    bool ground_implicit_controls   = false;
    bool zero_hold_time             = false;
    // Lattice MACH 4A parts: pull-up resistors on the I/O pins instead of
    // bus hold.
    bool pull_up                    = false;
    bool product_term_clocks        = false;
    unsigned reduce_global_clocks   = 0;
    unsigned runtime_quarters       = 0;
    unsigned source_route_limit     = 4096;
    std::string preplacement_policy = "No Change";
    std::string saved_placement;
    bool use_saved_placement     = false;
    bool automatic_input_pairing = true;
    bool iterate_partition       = true;
    // Optional native report observations, also retained on fitting failure.
    std::shared_ptr<FitterReportData> report;
    // A PLA read from a file replaces minimization of the design's
    // equations; the text is kept for the reports.
    std::shared_ptr<const FitterPla> supplied_pla;
    std::string supplied_pla_text;
    bool automatic_legacy_input_pairing = true;
    // Optional sink for the original fitter's warnings and INFO lines, each
    // stored with its severity. The fitters run their preparation once per
    // placement candidate; each text is kept once.
    std::shared_ptr<std::vector<std::string>> warnings;
    // Optional sink for the complete placement of a MACH 5 fit: the
    // placement that was given, followed by the records of every choice
    // that the fitter made itself.
    std::shared_ptr<std::string> used_placement;
    // Optional sink for the reports of a MACH 5 fit. The caller gives the
    // name of the design and the date line; the fit leaves the fitter
    // report in `text`, for a fit that it refuses too, and the placement
    // report and the timing report of a fit that it finishes.
    struct Mach5Report
    {
        std::string name, timestamp, text, placement, timing;
    };
    std::shared_ptr<Mach5Report> mach5_report;
    // Pins chosen by the placement on a logical device, not by the design:
    // they do not constrain the routing order of their inputs.
    std::vector<std::string> logical_pins;
    void warn(const std::string& text) const { message("warning: " + text); }
    void info(const std::string& text) const { message("info: " + text); }
    void message(const std::string& text) const
    {
        if (warnings && std::find(warnings->begin(), warnings->end(), text) == warnings->end())
            warnings->push_back(text);
    }
};

// Native MACH111 placement, routing and fuse assembly. Unsupported device
// resources and retry paths fail before any JEDEC is emitted.
FuseImage fit_mach111_fixed(const Design& design, OptimizerOptions options = {}, const FitterOptions& fitting = {});

}  // namespace machxl
