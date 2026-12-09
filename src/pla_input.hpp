#pragma once
#include "fitter.hpp"
#include "frontend.hpp"
#include "pla_text.hpp"
#include <string>
#include <vector>

namespace machxl {
// A fitter PLA as MACHFITR reads it: #AMD header records followed by an
// espresso PLA whose output labels carry the fitter functions. Such files
// come from MACHXL's minimizer and from other compilers that hand designs to
// MACHFITR.
struct MachfitrPla
{
    // Device, pins, nodes, groups and one equation per output column. The
    // equations hold the column's products; no further minimization applies.
    Design design;
    // The product rows exactly as written, keyed by the design's names.
    FitterPla pla;
    // The PLA text, kept for the fitter reports.
    std::string text;
    // The device as the DEVICE record spells it.
    std::string device_label;
    // JED_FILE, when the header names one.
    std::string jedec_file;
};

// Throws LogicError for malformed or unsupported input. Supported output
// functions are the ones MACHFITR's fitters implement: COM (no suffix), REG,
// T, G, C, RE, PR and OE.
MachfitrPla read_machfitr_pla(const std::string& text);

// MACHFITR's command line after the PLA name.
struct MachfitrOptions
{
    FitterOptions fitting;
    // +c: 22V10/MACH1xx/2xx set/reset compatibility. The minimizer's
    // polarity choice may change the external signal phase.
    bool set_reset_compatibility = false;
    // --compatibility: write what MACHFITR writes where the native fitter
    // otherwise deliberately differs, such as MACHXL's MACH446 power fuses.
    bool compatibility = false;
    std::string log_file;
    std::string placement_file;
    // --save-placement: where to write the complete placement of a MACH 5
    // fit, with the choices that the fitter made itself.
    std::string placement_output;
    // --fitter-reports: the directory for the fitter report of a MACH 5 fit.
    std::string fitter_reports;
    bool help = false;
};
// Options start from MACHFITR's defaults, which differ from MACHXL's
// project defaults: no balanced partitioning, spread placement or
// partition/place iteration unless requested. Throws LogicError for an
// unknown or malformed option.
MachfitrOptions parse_machfitr_options(const std::vector<std::string>& args);

// Fits a PLA with the native backend for its device.
FuseImage fit_machfitr_pla(const MachfitrPla& input, const MachfitrOptions& options);
}  // namespace machxl
