#include "binary_stdio.hpp"
#include "device_family.hpp"
#include "fitter.hpp"
#include "fitter_family.hpp"
#include "fitter_lc4k.hpp"
#include "fitter_mach5.hpp"
#include "fitter_metadata.hpp"
#include "fitter_modern.hpp"
#include "fitter_place_report.hpp"
#include "fitter_reports.hpp"
#include "frontend.hpp"
#include "logic.hpp"
#include "machxl_version.hpp"
#include "pla_input.hpp"
#include "pla_text.hpp"
#include "signature.hpp"
#include "simulation_placement.hpp"
#include "simulation_reports.hpp"
#include "simulator.hpp"
#include "synthesis.hpp"
#include "timing_report.hpp"
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <iterator>
#include <map>
#include <optional>
#include <sstream>
#include <utility>

namespace {
std::string read_file(const std::string& path)
{
    std::ifstream input(path, std::ios::binary);
    if (!input)
        throw machxl::LogicError("Cannot open file: " + path);
    return {(std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>()};
}
std::string report_timestamp(bool weekday = false)
{
    const auto now    = std::time(nullptr);
    const auto* local = std::localtime(&now);
    if (!local)
        throw machxl::LogicError("Cannot obtain report timestamp");
    std::ostringstream stamp;
    stamp.imbue(std::locale::classic());
    stamp << std::put_time(local, weekday ? "%a %b %d %H:%M:%S %Y" : "%b %d %H:%M:%S %Y");
    return stamp.str();
}
void reject_report_input_overwrites(const std::string& destination, const std::string& source,
                                    const std::vector<std::string>& extensions,
                                    const std::vector<std::filesystem::path>& inputs)
{
    if (destination.empty())
        return;
    const auto stem = std::filesystem::path(source).stem().string();
    for (const auto& extension : extensions) {
        const auto output   = std::filesystem::path(destination) / (stem + extension);
        const auto resolved = std::filesystem::weakly_canonical(output);
        for (const auto& input : inputs) {
            if (input.empty())
                continue;
            if (resolved == std::filesystem::weakly_canonical(input) ||
                (std::filesystem::exists(output) && std::filesystem::exists(input) &&
                 std::filesystem::equivalent(output, input)))
                throw machxl::LogicError("Report output would overwrite input: " + output.string());
        }
    }
}
void clear_previous_reports(const std::string& destination, const std::string& source,
                            const std::vector<std::string>& extensions)
{
    if (destination.empty())
        return;
    const std::filesystem::path directory(destination);
    std::filesystem::create_directories(directory);
    const auto stem = std::filesystem::path(source).stem().string();
    // Only the requested design's known outputs are replaced. Otherwise a
    // rejected rerun can leave an old successful placement beside a new TAL.
    for (const auto& extension : extensions) {
        const auto path = directory / (stem + extension);
        if (std::filesystem::is_directory(path))
            throw machxl::LogicError("Report output is a directory: " + path.string());
        std::filesystem::remove(path);
    }
}
void write_reports(const std::string& destination, const std::string& source,
                   const std::vector<std::pair<std::string, const std::string*>>& reports)
{
    const std::filesystem::path directory(destination);
    std::filesystem::create_directories(directory);
    const auto stem = std::filesystem::path(source).stem().string();
    for (const auto& report : reports) {
        if (report.second->empty())
            continue;
        const auto path = directory / (stem + report.first);
        std::ofstream file(path, std::ios::binary | std::ios::trunc);
        file << *report.second;
        file.close();
        if (!file)
            throw machxl::LogicError("Cannot write report: " + path.string());
    }
}
std::string lower_case(std::string text)
{
    for (auto& c : text)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return text;
}
// The reports name the design file the way the original prints it: all
// lower case in the place report, with a capital first letter elsewhere.
std::string capitalized(std::string text)
{
    text = lower_case(std::move(text));
    if (!text.empty())
        text.front() = static_cast<char>(std::toupper(static_cast<unsigned char>(text.front())));
    return text;
}
// Time since `start` as hh:mm:ss.
std::string elapsed_since(std::chrono::steady_clock::time_point start)
{
    const auto seconds =
        std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - start).count();
    std::ostringstream elapsed;
    elapsed << std::setfill('0') << std::setw(2) << seconds / 3600 << ':' << std::setw(2) << (seconds / 60) % 60 << ':'
            << std::setw(2) << seconds % 60;
    return elapsed.str();
}
// The file beside `source` with `extension`, in upper case if that exists
// and in lower case otherwise.
std::filesystem::path find_sibling_file(const std::string& source, const std::string& extension)
{
    auto path = std::filesystem::path(source);
    path.replace_extension(extension);
    if (!std::filesystem::exists(path))
        path.replace_extension(lower_case(extension));
    return path;
}
// The sink for the fitter report of a MACH 5 fit when `directory` asks for
// one: the report takes the name of the input file.
void request_mach5_report(machxl::FitterOptions& fitting, const std::string& directory, const std::string& input)
{
    if (directory.empty())
        return;
    fitting.mach5_report            = std::make_shared<machxl::FitterOptions::Mach5Report>();
    fitting.mach5_report->name      = std::filesystem::path(input).stem().string();
    fitting.mach5_report->timestamp = report_timestamp(true);
}
// Writes the report that a MACH 5 fit left, of a fit that was refused too.
void write_mach5_report(const machxl::FitterOptions& fitting, const std::string& directory, const std::string& input)
{
    if (!fitting.mach5_report || fitting.mach5_report->text.empty())
        return;
    const auto& report = *fitting.mach5_report;
    // A fit that was refused has no placement and no timing: reports of
    // an earlier fit do not stay beside its report.
    if (report.placement.empty())
        clear_previous_reports(directory, input, {".PRD", ".TAL"});
    write_reports(directory, input, {{".RPT", &report.text}, {".PRD", &report.placement}, {".TAL", &report.timing}});
}
// Writes `text` as `<path>.new`, runs `rest` for the outputs that follow
// and only then renames the file to `path`. A run that fails on the way
// removes the file it wrote and leaves an earlier `path` as it was.
template <typename Rest>
void write_jedec_last(const std::filesystem::path& path, const std::string& text, Rest&& rest)
{
    auto temporary = path;
    temporary += ".new";
    bool created = false;
    try {
        std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
        created = out.is_open();
        out << text;
        out.close();
        if (!created || !out)
            throw machxl::LogicError("Cannot write " + path.string());
        rest();
        std::error_code error;
        std::filesystem::rename(temporary, path, error);
        if (error)
            throw machxl::LogicError("Cannot write " + path.string() + ": " + error.message());
    } catch (...) {
        if (created) {
            std::error_code ignored;
            std::filesystem::remove(temporary, ignored);
        }
        throw;
    }
}

std::string lower_extension(const std::string& path)
{
    auto extension = std::filesystem::path(path).extension().string();
    for (auto& c : extension)
        c = char(std::tolower(static_cast<unsigned char>(c)));
    return extension;
}

// An ispMACH 4000 fit: of a .tt4 PLA, or of a fitter PLA that names an
// LC4000 part. `options` are the arguments after the input.
int run_lc4k(const std::string& input_path, const std::vector<std::string>& options)
{
    std::string part_name, constraints, reports, speed, timing = "ON", netlist = "OFF";
    machxl::lc4k::FitOptions fit_options;
    std::vector<machxl::lc4k::TimingTarget> targets;  // of -str tpd_target and the like
    for (std::size_t i = 0; i < options.size(); ++i) {
        const auto& option = options[i];
        auto value         = [&]() -> const std::string& {
            if (++i == options.size())
                throw machxl::LogicError(option + " requires a value");
            return options[i];
        };
        if (option == "-dev" || option == "-d")
            part_name = value();
        else if (option == "-lci")
            constraints = value();
        else if (option == "--fitter-reports")
            reports = value();
        else if (option == "--spread")
            fit_options.spread = true;
        else if (option == "-t")
            fit_options.input_registers = false;
        else if (option == "-sh" || option == "+sh")
            fit_options.zero_hold = option == "-sh";
        else if (option == "-log")
            value();
        else if (option == "-str" || option == "-strategy") {
            const auto& name = value();
            auto setting     = value();
            for (auto& c : setting)
                c = char(std::toupper(static_cast<unsigned char>(c)));
            if (name == "tPD" || name == "tpd")
                speed = std::move(setting);
            else if (name == "timing_report" && (setting == "ON" || setting == "OFF" || setting == "ALL"))
                timing = std::move(setting);
            else if (name == "Verilog_sim" && (setting == "SDF" || setting == "VERILOG" || setting == "OFF"))
                netlist = std::move(setting);
            else if (name == "timing_netlist" && (setting == "ON" || setting == "OFF"))
                netlist = setting == "ON" ? "SDF" : "OFF";
            else if (name == "timing_driven" && (setting == "ON" || setting == "OFF" || setting == "SPEED")) {
                fit_options.timing_driven = setting != "OFF";
                fit_options.speed_first   = setting == "SPEED";
            } else if (name == "tpd_target" || name == "tco_target" || name == "tsu_target" || name == "fmax_target")
                targets.push_back(machxl::lc4k::timing_target(name.substr(0, name.find('_')), setting, name));
            else
                throw machxl::LogicError("-str " + name + " " + options[i] +
                                         " is not supported for an ispMACH 4000 fit");
        } else
            throw machxl::LogicError("option " + option + " is not supported for an ispMACH 4000 fit");
    }
    const auto text = read_file(input_path);
    const auto stem = std::filesystem::path(input_path).stem().string();
    machxl::lc4k::Design design;
    std::optional<machxl::lc4k::Part> part;
    if (lower_extension(input_path) == ".tt4") {
        design = machxl::lc4k::read_tt4(text, stem);
    } else {
        const auto input = machxl::read_machfitr_pla(text);
        part             = machxl::lc4k::select_part(input.device_label);
        if (!part)
            throw machxl::LogicError("unsupported device " + input.device_label);
        design = machxl::lc4k::design_from_pla(input, *part);
    }
    if (!constraints.empty())
        machxl::lc4k::apply_lci(design, read_file(constraints));
    design.targets.insert(design.targets.end(), targets.begin(), targets.end());
    if (!part_name.empty())
        design.part = part_name;
    if (!part || !part_name.empty() || (!constraints.empty() && design.part != part->label)) {
        if (design.part.empty())
            throw machxl::LogicError("no part: name one with -dev or in the [Device] section of -lci");
        part = machxl::lc4k::select_part(design.part);
        if (!part)
            throw machxl::LogicError("unknown ispMACH 4000 part " + design.part);
    }
    const auto& grade = machxl::lc4k::speed_grade(*part, speed, design.speed);
    fit_options.speed = &grade;
    auto result       = machxl::lc4k::fit(design, *part, fit_options);
    if (timing != "OFF")
        result.report += machxl::lc4k::timing_report(result.netlist, grade, timing == "ALL");
    // A timing target the fit misses is a warning: the fit is still made.
    for (const auto& missed : machxl::lc4k::timing_summary(result.netlist, grade).missed)
        std::cerr << input_path << ": warning: timing target " << missed << '\n';
    // $FUSECRAFT_FIT_SUMMARY: FuseCraft compares two fits of a design by the
    // longest path.  $LINCUPL_FIT_SUMMARY is what FuseCraft set before 3.0,
    // when it was called LinCUPL.
    const char* summary = std::getenv("FUSECRAFT_FIT_SUMMARY");
    if (!summary || !*summary)
        summary = std::getenv("LINCUPL_FIT_SUMMARY");
    if (summary && *summary) {
        const int worst = machxl::lc4k::worst_delay(result.netlist, grade);
        std::ofstream out(summary, std::ios::binary);
        if (worst >= 0)
            out << "delay " << worst / 100 << '.' << std::setw(2) << std::setfill('0') << worst % 100 << "0\n";
    }
    auto jedec_path = std::filesystem::path(input_path);
    jedec_path.replace_extension(".jed");
    write_jedec_last(jedec_path, machxl::lc4k::jedec_text(result.image, unsigned(part->die().cols)), [&] {
        if (netlist != "OFF") {
            // The Verilog netlist and its SDF file beside the input.
            const auto files =
                machxl::lc4k::simulation_files(result.netlist, grade, stem, netlist == "SDF", MACHXL_VERSION);
            auto base = std::filesystem::path(input_path);
            for (const auto& [extension, text] :
                 {std::make_pair(".vo", &files.verilog), std::make_pair(".sdo", &files.sdf)}) {
                if (extension == std::string(".sdo") && netlist != "SDF")
                    continue;
                base.replace_extension(extension);
                std::ofstream out(base, std::ios::binary);
                if (!(out << *text) || !out.flush())
                    throw machxl::LogicError("Cannot write " + base.string());
            }
        }
        if (reports.empty())
            return;
        std::filesystem::create_directories(reports);
        const auto path = std::filesystem::path(reports) / (stem + ".rpt");
        std::ofstream out(path, std::ios::binary);
        if (!(out << result.report) || !out.flush())
            throw machxl::LogicError("Cannot write " + path.string());
    });
    return 0;
}

// The part a fitter PLA names, when it is an ispMACH 4000 part.
bool names_lc4k_part(const std::string& path)
{
    std::ifstream in(path, std::ios::binary);
    for (std::string line; std::getline(in, line);) {
        if (line.compare(0, 5, "#AMD ") != 0)
            continue;
        std::istringstream words(line.substr(5));
        std::string key, value;
        words >> key >> value;
        for (auto& c : key)
            c = char(std::toupper(static_cast<unsigned char>(c)));
        if (key == "DEVICE") {
            try {
                return machxl::lc4k::select_part(value).has_value();
            } catch (const machxl::LogicError&) {
                return true;
            }
        }
    }
    return false;
}

// MACHFITR mode: fit a PLA that a compiler wrote for MACHFITR and write
// the JEDEC file beside it, as MACHFITR NAME.PLA [OPTION...] does.
int run_machfitr(const std::vector<std::string>& args)
{
    if (!args.empty() && !args[0].empty() && args[0][0] != '-' && args[0][0] != '+' &&
        (lower_extension(args[0]) == ".tt4" || names_lc4k_part(args[0]))) {
        try {
            return run_lc4k(args[0], {args.begin() + 1, args.end()});
        } catch (const std::runtime_error& error) {
            std::cerr << args[0] << ": " << error.what() << '\n';
            return 1;
        } catch (const std::exception& error) {
            std::cerr << args[0] << ": internal error: " << error.what() << '\n';
            return 1;
        }
    }
    const std::string usage =
        "Usage: machfitr input.pla [+r] [+s] [+sh] [+pu] [+e] [+g|-g] [-t] [j=N] [l=N] [x=N] "
        "[-log file] [+p file] [--save-placement file] [--fitter-reports dir]\n";
    if (args.empty() || args[0].empty() || args[0][0] == '-' || args[0][0] == '+') {
        std::cerr << usage;
        return 2;
    }
    const auto& pla_path = args[0];
    try {
        const auto options = machxl::parse_machfitr_options({args.begin() + 1, args.end()});
        if (options.help) {
            std::cout << usage;
            return 0;
        }
        auto options_used = options;
        auto& fitting     = options_used.fitting;
        if (fitting.use_saved_placement) {
            if (options.placement_file.empty())
                throw machxl::LogicError("+p requires a placement file");
            fitting.saved_placement = read_file(options.placement_file);
        }
        fitting.warnings = std::make_shared<std::vector<std::string>>();
        if (!options.placement_output.empty())
            fitting.used_placement = std::make_shared<std::string>();
        request_mach5_report(fitting, options.fitter_reports, pla_path);
        reject_report_input_overwrites(options.fitter_reports, pla_path, {".RPT", ".PRD", ".TAL"},
                                       {pla_path, options.placement_file});
        const auto input = machxl::read_machfitr_pla(read_file(pla_path));
        auto jedec_path  = std::filesystem::path(pla_path);
        jedec_path.replace_extension(".jed");
        machxl::FuseImage image;
        try {
            image = machxl::fit_machfitr_pla(input, options_used);
        } catch (...) {
            for (const auto& warning : *fitting.warnings)
                std::cerr << pla_path << ": " << warning << '\n';
            write_mach5_report(fitting, options.fitter_reports, pla_path);
            throw;
        }
        write_mach5_report(fitting, options.fitter_reports, pla_path);
        for (const auto& warning : *fitting.warnings)
            std::cerr << pla_path << ": " << warning << '\n';
        write_jedec_last(jedec_path, machxl::serialize_jedec(image), [&] {
            if (fitting.used_placement) {
                std::ofstream placement(options.placement_output, std::ios::binary);
                if (!(placement << *fitting.used_placement) || !placement.flush())
                    throw machxl::LogicError("Cannot write " + options.placement_output);
            }
        });
        return 0;
    } catch (const std::runtime_error& error) {
        std::cerr << pla_path << ": " << error.what() << '\n';
        return 1;
    } catch (const std::exception& error) {
        std::cerr << pla_path << ": internal error: " << error.what() << '\n';
        return 1;
    }
}

enum class Output
{
    None,
    Pla,
    Jedec
};
// The command line of a compilation.
struct Invocation
{
    std::string source_path, settings_path, placement_path, reports_path, fitter_reports_path, saved_placement_path;
    bool compatibility = false, simulate = false;
    Output mode = Output::None;
};
// Fills `run` from the command line. It throws on the first invalid
// argument, with the source path read so far.
void parse_arguments(int argc, char** argv, Invocation& run)
{
    auto& source_path   = run.source_path;
    auto& compatibility = run.compatibility;
    auto& simulate      = run.simulate;
    auto& mode          = run.mode;
    // Options that take a value, each allowed once.
    const std::map<std::string, std::string*> valued{{"--settings", &run.settings_path},
                                                     {"--placement", &run.placement_path},
                                                     {"--simulation-reports", &run.reports_path},
                                                     {"--fitter-reports", &run.fitter_reports_path},
                                                     {"--save-placement", &run.saved_placement_path}};
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        const auto option     = valued.find(arg);
        if (option != valued.end()) {
            if (!option->second->empty())
                throw machxl::LogicError("Repeated argument: " + arg);
            // Another option where the value should be is a missing value.
            if (i + 1 >= argc || !*argv[i + 1] || std::string(argv[i + 1]).compare(0, 2, "--") == 0)
                throw machxl::LogicError("Missing value after " + arg);
            *option->second = argv[++i];
        } else if (arg == "--emit-pla" || arg == "--emit-jedec") {
            if (mode != Output::None)
                throw machxl::LogicError("Repeated or conflicting argument: " + arg);
            mode = arg == "--emit-pla" ? Output::Pla : Output::Jedec;
        } else if (arg == "--simulate" || arg == "--compatibility") {
            auto& flag = arg == "--simulate" ? simulate : compatibility;
            if (flag)
                throw machxl::LogicError("Repeated argument: " + arg);
            flag = true;
        } else if (arg.empty() || arg.front() == '-')
            throw machxl::LogicError("Unknown argument: " + arg);
        else if (!source_path.empty())
            throw machxl::LogicError("More than one input file: " + arg);
        else
            source_path = arg;
    }
}
void print_usage()
{
    std::cerr << "Usage: machxl --emit-pla input.pds [--settings input.mxl] [--compatibility]\n"
              << "       machxl --emit-jedec input.pds [--settings input.mxl] [--compatibility] [--simulate] "
                 "[--placement input.plc]\n"
              << "--simulate runs source test commands and adds JEDEC vectors.\n"
              << "--simulation-reports DIR writes DOS-format HST/TRF files; requires --simulate.\n"
              << "--fitter-reports DIR writes RPT/PRD/TAL files; requires --emit-jedec.\n"
              << "--save-placement FILE writes the placement of a MACH 5 fit; requires --emit-jedec.\n"
              << "--compatibility reproduces confirmed original DOS defects.\n"
              << "JEDEC: unsupported device resources fail explicitly.\n";
}
// The option combinations and placement settings that cannot be compiled.
void check_arguments(const Invocation& run, const machxl::CompilerSettings& settings)
{
    const auto& reports_path        = run.reports_path;
    const auto& fitter_reports_path = run.fitter_reports_path;
    const bool compatibility        = run.compatibility;
    const bool simulate             = run.simulate;
    const auto mode                 = run.mode;
    if (simulate && mode != Output::Jedec)
        throw machxl::LogicError("--simulate requires --emit-jedec");
    if (!reports_path.empty() && !simulate)
        throw machxl::LogicError("--simulation-reports requires --simulate");
    if (!fitter_reports_path.empty() && mode != Output::Jedec)
        throw machxl::LogicError("--fitter-reports requires --emit-jedec");
    if (!run.saved_placement_path.empty() && mode != Output::Jedec)
        throw machxl::LogicError("--save-placement requires --emit-jedec");
    if (simulate && !compatibility && settings.get("SIM_PLACE") != "Last successful placement" &&
        settings.get("SIM_PLACE") != "Design file" && settings.get("SIM_PLACE") != "Saved placement")
        throw machxl::LogicError("Unknown simulation placement: " + settings.get("SIM_PLACE"));
    if (mode == Output::Jedec && !compatibility && settings.get("FITR_PLACE") != "Last successful placement" &&
        settings.get("FITR_PLACE") != "Design file" && settings.get("FITR_PLACE") != "Saved placement")
        throw machxl::LogicError("Unknown fitter placement: " + settings.get("FITR_PLACE"));
}
// SIMF_OPT: the auxiliary NAME.SIM simulation, after the STRING aliases of
// NAME.TBL when that exists.
std::string read_auxiliary_simulation(const std::string& source_path)
{
    std::string auxiliary_simulation;
    auto path = std::filesystem::path(source_path);
    path.replace_extension(".SIM");
    if (!std::filesystem::exists(path))
        path.replace_extension(".sim");
    auxiliary_simulation = read_file(path.string());
    auto table           = std::filesystem::path(source_path);
    table.replace_extension(".TBL");
    if (!std::filesystem::exists(table))
        table.replace_extension(".tbl");
    if (std::filesystem::exists(table))
        auxiliary_simulation = read_file(table.string()) + "\n" + auxiliary_simulation;
    return auxiliary_simulation;
}
machxl::FitterOptions fitter_options(const machxl::CompilerSettings& settings, const Invocation& run,
                                     const std::string& saved_placement)
{
    const auto& placement_path = run.placement_path;
    machxl::FitterOptions fitting{settings.yes_no("BALANCED_PAR"), settings.yes_no("SPREAD_PL")};
    if (!run.fitter_reports_path.empty())
        fitting.report = std::make_shared<machxl::FitterReportData>();
    fitting.warnings                       = std::make_shared<std::vector<std::string>>();
    fitting.source_route_limit             = settings.yes_no("ROUTE_PER_PL") ? 2 : 4096;
    fitting.iterate_partition              = settings.yes_no("ITERATE_FITR");
    fitting.runtime_quarters               = settings.integer("M3XX_RUNTIME");
    fitting.automatic_input_pairing        = settings.fitter_yes_no("P_N");
    fitting.automatic_legacy_input_pairing = settings.fitter_yes_no("PAIR");
    fitting.use_saved_placement            = !placement_path.empty();
    fitting.saved_placement                = saved_placement;
    fitting.preplacement_policy            = settings.get("M3XX_PREPLACE");
    fitting.ground_implicit_controls       = !settings.yes_no("M3XX_SET_RST");
    fitting.zero_hold_time                 = settings.yes_no("ZERO_HOLD_TM");
    fitting.pull_up                        = settings.values().count("PULL_UP") && settings.yes_no("PULL_UP");
    fitting.product_term_clocks            = settings.yes_no("PTERM_CLK");
    fitting.reduce_global_clocks           = settings.yes_no("SIZE_REDUCE") ? settings.integer("SIZE_REDUCE_N") : 0;
    return fitting;
}
// The original prints its messages phase by phase: the global node, the
// device note, the signal walk, unreferenced pins, unreferenced nodes and
// last the clock rules.
void print_fitter_warnings(const std::string& source_path, const machxl::FitterOptions& fitting)
{
    const auto phase = [](const std::string& message) {
        const auto code = message.substr(message.find(": ") + 2, 5);
        return code == "z5037"   ? 0
               : code == "z5109" ? 1
               : code == "z5029" || code == "z5064" || code == "z5065" || code == "z5068" || code == "z5070" ||
                       code == "z5128"
                   ? 2
               : code == "z5073"                    ? 3
               : code == "z5071"                    ? 4
               : code == "z5121" || code == "z5056" ? 6
                                                    : 5;
    };
    std::stable_sort(fitting.warnings->begin(), fitting.warnings->end(),
                     [&](const auto& a, const auto& b) { return phase(a) < phase(b); });
    for (const auto& warning : *fitting.warnings)
        std::cerr << source_path << ": " << warning << '\n';
    fitting.warnings->clear();
}
// Refuses report outputs that would overwrite an input, then removes the
// reports of an earlier run.
void prepare_report_outputs(const Invocation& run, const machxl::CompilerSettings& settings, bool use_auxiliary)
{
    const auto& source_path         = run.source_path;
    const auto& reports_path        = run.reports_path;
    const auto& fitter_reports_path = run.fitter_reports_path;
    std::vector<std::filesystem::path> report_inputs{source_path, run.settings_path, run.placement_path};
    if (use_auxiliary) {
        report_inputs.push_back(find_sibling_file(source_path, ".SIM"));
        report_inputs.push_back(find_sibling_file(source_path, ".TBL"));
    }
    if (run.simulate && settings.get("SIM_PLACE") == "Saved placement")
        report_inputs.push_back(find_sibling_file(source_path, ".BLC"));
    reject_report_input_overwrites(fitter_reports_path, source_path, {".RPT", ".PRD", ".TAL"}, report_inputs);
    reject_report_input_overwrites(reports_path, source_path, {".HST", ".TRF"}, report_inputs);
    clear_previous_reports(fitter_reports_path, source_path, {".RPT", ".PRD", ".TAL"});
    clear_previous_reports(reports_path, source_path, {".HST", ".TRF"});
}
// The reports of a failed fit: the timing report, and the resource and
// placement reports when the fitter completed its trial.
void write_failure_reports(const Invocation& run, const machxl::CompilerSettings& settings,
                           const machxl::Design& design, const machxl::FitterOptions& fitting,
                           const std::string& filename, const std::string& start_stamp,
                           std::chrono::steady_clock::time_point start_time)
{
    const auto& source_path         = run.source_path;
    const auto& fitter_reports_path = run.fitter_reports_path;
    if (fitting.report && !fitting.report->optimized_pla.empty()) {
        const auto& captured = *fitting.report;
        const auto timing    = machxl::render_timing_report(
            captured.optimized_design ? *captured.optimized_design : design, captured.optimized_pla, nullptr, filename);
        std::string resource, placement;
        std::vector<std::pair<std::string, const std::string*>> reports{{".TAL", &timing}};
        if (captured.complete) {
            const auto end_stamp = report_timestamp(true);
            resource = machxl::render_fitter_report(design.device, captured, settings, capitalized(filename),
                                                    end_stamp.substr(4));
            reports.push_back({".RPT", &resource});
            if (captured.retained_image) {
                placement = machxl::render_fitter_place_report(*captured.retained_image, captured, settings,
                                                               lower_case(filename), start_stamp, end_stamp,
                                                               elapsed_since(start_time));
                reports.push_back({".PRD", &placement});
            }
        }
        write_reports(fitter_reports_path, source_path, reports);
    }
}
void write_fitter_reports(const Invocation& run, const machxl::CompilerSettings& settings, const machxl::Design& design,
                          const machxl::FuseImage& image, const std::string& filename, const std::string& start_stamp,
                          std::chrono::steady_clock::time_point start_time)
{
    const auto& source_path         = run.source_path;
    const auto& fitter_reports_path = run.fitter_reports_path;
    if (!image.fitter_report)
        throw machxl::LogicError("Missing fitting report observations");
    const auto end_stamp = report_timestamp(true);
    const auto elapsed   = elapsed_since(start_time);
    const auto& captured = *image.fitter_report;
    const auto resource =
        machxl::render_fitter_report(design.device, captured, settings, capitalized(filename), end_stamp.substr(4));
    const auto placement = machxl::render_fitter_place_report(image, captured, settings, lower_case(filename),
                                                              start_stamp, end_stamp, elapsed);
    const auto timing    = machxl::render_timing_report(captured.optimized_design ? *captured.optimized_design : design,
                                                        captured.optimized_pla, &captured, filename);
    write_reports(fitter_reports_path, source_path, {{".RPT", &resource}, {".PRD", &placement}, {".TAL", &timing}});
}
// Runs the source's simulation on the fitted device and adds its vectors
// to `image`; fills the simulation reports when they are requested.
void simulate_fitted(const Invocation& run, const machxl::CompilerSettings& settings, machxl::Design& source_design,
                     bool modern, machxl::FuseImage& image, std::string& history_report, std::string& trace_report)
{
    const auto& source_path  = run.source_path;
    const auto& reports_path = run.reports_path;
    const bool compatibility = run.compatibility;
    // A MACH 5 design is simulated as the source declares its signals and
    // as it was fitted. The JEDEC file of these parts has no test vectors.
    const bool mach5 = machxl::mach_family(source_design.device) == '5';
    machxl::SimulationOptions simulation_options;
    simulation_options.collect_reports = !reports_path.empty();
    machxl::SimulationPinMap pin_map{image.pin_signals, image.pin_inverted};
    pin_map.nodes          = image.node_signals;
    const auto& simulation_design = mach5 && source_design.declared ? *source_design.declared : source_design;
    machxl::SimulationFitModel saved_simulation_model;
    bool generate_vectors                       = !mach5;
    simulation_options.placement                = &pin_map;
    simulation_options.fitted_model             = &image.simulation_model;
    simulation_options.require_fitted_registers = true;
    if (!mach5 && settings.get("SIM_PLACE") != "Last successful placement") {
        simulation_options.fitted_model             = nullptr;
        simulation_options.require_fitted_registers = false;
        const bool source_as_placement              = compatibility && settings.get("SIM_PLACE") != "Saved placement" &&
                                                      settings.get("SIM_PLACE") != "Design file";
        const bool saved = settings.get("SIM_PLACE") == "Saved placement" || source_as_placement;
        const std::string text =
            saved ? read_file(source_as_placement ? source_path : find_sibling_file(source_path, ".BLC").string())
                  : std::string{};
        auto placement = machxl::prepare_simulation_placement(source_design, saved ? &text : nullptr);
        pin_map        = std::move(placement.pins);
        simulation_options.register_power_up = std::move(placement.register_power_up);
        saved_simulation_model               = std::move(placement.model);
        if (saved)
            simulation_options.fitted_model = &saved_simulation_model;
        generate_vectors = !placement.floating_pins;
        if (!generate_vectors)
            std::cerr << source_path << ": warning: D2200: floating simulation pins disable JEDEC test vectors\n";
        else if (modern && !saved) {
            generate_vectors = false;
            std::cerr << source_path
                      << ": warning: D2290: this device requires a placement file for JEDEC test vectors\n";
        }
    }
    simulation_options.legacy_set_reset = settings.yes_no("EQN_22V10");
    simulation_options.max_vectors      = 30000;
    auto result                         = machxl::simulate_design(simulation_design, std::move(simulation_options));
    if (!reports_path.empty()) {
        history_report = machxl::render_simulation_history(simulation_design, result, pin_map);
        trace_report   = machxl::render_simulation_trace(simulation_design, result, pin_map);
    }
    image.has_test_vectors = generate_vectors;
    if (generate_vectors)
        image.test_vectors = machxl::encode_simulation_vectors(result, pin_map);
    for (const auto& mismatch : result.mismatches)
        std::cerr << source_path << ": warning: simulation CHECK mismatch at vector " << mismatch.vector << " for "
                  << mismatch.signal << '\n';
    if (result.vectors_disabled_by_preload && !mach5)
        std::cerr << source_path << ": simulation PRELOAD disabled subsequent JEDEC vectors\n";
}
// Fits a design for a MACH 5 part. The fit works on the fitter PLA of the
// design, which carries the places that the source gives its signals, and
// on the records of a placement file if there is one. It chooses whatever
// both leave open.
machxl::FuseImage fit_mach5_source(machxl::Design& design, const machxl::OptimizerOptions& optimizer,
                                   machxl::FitterOptions& fitting, const Invocation& run)
{
    fitting.supplied_pla = std::make_shared<machxl::FitterPla>(machxl::synthesize_fitter_pla(design, optimizer));
    if (!run.saved_placement_path.empty())
        fitting.used_placement = std::make_shared<std::string>();
    request_mach5_report(fitting, run.fitter_reports_path, run.source_path);
    machxl::FuseImage image;
    try {
        image = machxl::fit_mach5_placed(design, fitting);
    } catch (...) {
        write_mach5_report(fitting, run.fitter_reports_path, run.source_path);
        throw;
    }
    write_mach5_report(fitting, run.fitter_reports_path, run.source_path);
    if (fitting.used_placement) {
        std::ofstream placement(run.saved_placement_path, std::ios::binary);
        if (!(placement << *fitting.used_placement) || !placement.flush())
            throw machxl::LogicError("Cannot write " + run.saved_placement_path);
    }
    return image;
}
// Fits the synthesized design and returns the JEDEC text. On a failed fit
// it prints the warnings and writes the reports so far before rethrowing.
std::string fit_jedec(const Invocation& run, const machxl::CompilerSettings& settings, bool use_auxiliary,
                      const std::string& saved_placement, machxl::Design& source_design, machxl::Design& design,
                      const machxl::SynthesisOptions& options, bool modern, std::string& history_report,
                      std::string& trace_report)
{
    const auto& source_path         = run.source_path;
    const auto& fitter_reports_path = run.fitter_reports_path;
    auto fitting                    = fitter_options(settings, run, saved_placement);
    if (machxl::mach_family(design.device) == '5') {
        // The fit writes a report of its own.
        fitting.report.reset();
        if (!fitter_reports_path.empty()) {
            reject_report_input_overwrites(fitter_reports_path, source_path, {".RPT", ".PRD", ".TAL"},
                                           {source_path, run.settings_path, run.placement_path});
            clear_previous_reports(fitter_reports_path, source_path, {".RPT", ".PRD", ".TAL"});
        }
        if (!run.reports_path.empty()) {
            std::vector<std::filesystem::path> inputs{source_path, run.settings_path, run.placement_path};
            if (use_auxiliary) {
                inputs.push_back(find_sibling_file(source_path, ".SIM"));
                inputs.push_back(find_sibling_file(source_path, ".TBL"));
            }
            reject_report_input_overwrites(run.reports_path, source_path, {".HST", ".TRF"}, inputs);
            clear_previous_reports(run.reports_path, source_path, {".HST", ".TRF"});
        }
        try {
            auto image = fit_mach5_source(design, options.optimizer, fitting, run);
            print_fitter_warnings(source_path, fitting);
            if (run.simulate)
                simulate_fitted(run, settings, source_design, modern, image, history_report, trace_report);
            return machxl::serialize_jedec(image);
        } catch (...) {
            print_fitter_warnings(source_path, fitting);
            throw;
        }
    }
    if (!run.saved_placement_path.empty())
        throw machxl::LogicError("--save-placement writes the placement of a MACH 5 fit only");
    prepare_report_outputs(run, settings, use_auxiliary);
    const auto start_time  = std::chrono::steady_clock::now();
    const std::string start_stamp = fitter_reports_path.empty() ? std::string{} : report_timestamp(true);
    const auto filename    = std::filesystem::path(source_path).filename().string();
    machxl::FuseImage image;
    try {
        image = design.device == "MACH111" ? machxl::fit_mach111_fixed(design, options.optimizer, fitting)
                : modern                   ? machxl::fit_mach_modern(design, options.optimizer, fitting)
                                           : machxl::fit_mach_family_fixed(design, options.optimizer, fitting);
    } catch (...) {
        print_fitter_warnings(source_path, fitting);
        // Preserve the actual retained trial while keeping failure status
        // and withholding all programming output.
        write_failure_reports(run, settings, design, fitting, filename, start_stamp, start_time);
        throw;
    }
    print_fitter_warnings(source_path, fitting);
    image.dos_compatibility = run.compatibility;
    machxl::apply_signature(image, design.signature);
    if (!fitter_reports_path.empty())
        write_fitter_reports(run, settings, design, image, filename, start_stamp, start_time);
    if (run.simulate)
        simulate_fitted(run, settings, source_design, modern, image, history_report, trace_report);
    return machxl::serialize_jedec(image);
}
}  // namespace

int main(int argc, char** argv)
{
    machxl::use_binary_stdio();
    // Installed or linked as machfitr, the program takes MACHFITR's
    // command line; --machfitr selects the same mode explicitly.
    auto program = lower_case(std::filesystem::path(argv[0]).stem().string());
    if (program == "machfitr")
        return run_machfitr({argv + 1, argv + argc});
    if (argc >= 2 && std::string(argv[1]) == "--machfitr")
        return run_machfitr({argv + 2, argv + argc});
    if (argc == 2 && std::string(argv[1]) == "--version") {
        std::cout << "OpenMachXL " MACHXL_VERSION " (" MACHXL_RELEASE_DATE ")\n";
        return 0;
    }
    Invocation run;
    const auto& source_path = run.source_path;
    try {
        parse_arguments(argc, argv, run);
        if (run.mode == Output::None || source_path.empty()) {
            print_usage();
            return 2;
        }
        const auto& placement_path = run.placement_path;
        const auto& reports_path   = run.reports_path;
        const bool compatibility   = run.compatibility;
        const bool simulate        = run.simulate;
        const auto mode            = run.mode;
        machxl::CompilerSettings settings;
        if (!run.settings_path.empty())
            settings.parse(read_file(run.settings_path), compatibility);
        check_arguments(run, settings);
        std::string auxiliary_simulation;
        const bool use_auxiliary = simulate && settings.yes_no("SIMF_OPT");
        if (use_auxiliary)
            auxiliary_simulation = read_auxiliary_simulation(source_path);
        auto options                       = machxl::synthesis_options(settings);
        options.frontend.dos_compatibility = compatibility;
        if (!placement_path.empty() && mode != Output::Jedec)
            throw machxl::LogicError("--placement requires --emit-jedec");
        // MACHSP 2.1 omits the filename after +P for FITR_PLACE. Explicit
        // --placement exposes the working standalone MACHFITR operation.
        if (mode == Output::Jedec && placement_path.empty() && !compatibility &&
            settings.get("FITR_PLACE") != "Design file") {
            const auto extension = settings.get("FITR_PLACE") == "Saved placement" ? ".BLC" : ".PLC";
            run.placement_path   = find_sibling_file(source_path, extension).string();
        }
        const std::string saved_placement  = placement_path.empty() ? std::string{} : read_file(placement_path);
        auto source_design                 = machxl::parse_design(read_file(source_path), options.frontend,
                                                                  use_auxiliary ? &auxiliary_simulation : nullptr);
        options                            = machxl::synthesis_options(settings, source_design.device);
        options.frontend.dos_compatibility = compatibility;
        for (const auto& diagnostic : source_design.diagnostics)
            std::cerr << source_path << ": warning: " << diagnostic << '\n';
        // Simulation still needs the equations as declared before synthesis.
        auto design    = simulate ? machxl::transform_synthesis(source_design, options)
                                  : machxl::transform_synthesis(std::move(source_design), options);
        const auto die = machxl::mach_die(design.device);
        const bool modern =
            die == "MACH355" || die == "MACH435" || die == "MACH445" || die == "MACH446" || die == "MACH465";
        // Build the complete result before writing anything on a failed compilation.
        std::string output, history_report, trace_report;
        if (mode == Output::Pla)
            output =
                machxl::emit_pla(design, std::filesystem::path(source_path).filename().string(), options.optimizer);
        else
            output = fit_jedec(run, settings, use_auxiliary, saved_placement, source_design, design, options, modern,
                               history_report, trace_report);
        if (!reports_path.empty())
            write_reports(reports_path, source_path, {{".HST", &history_report}, {".TRF", &trace_report}});
        std::cout << output;
        // A full disk or a closed pipe must not pass for a compiled design.
        if (!std::cout.flush())
            throw machxl::LogicError("Cannot write the output");
        return 0;
    } catch (const std::runtime_error& error) {
        // LogicError and the placers' failures: the input cannot be compiled.
        std::cerr << (source_path.empty() ? "machxl" : source_path) << ": " << error.what() << '\n';
        return 1;
    } catch (const std::exception& error) {
        // Anything else is a violated internal assumption, not a statement
        // about the design; a bare library text such as "vector" says nothing.
        std::cerr << (source_path.empty() ? "machxl" : source_path) << ": internal error: " << error.what() << '\n';
        return 1;
    }
}
