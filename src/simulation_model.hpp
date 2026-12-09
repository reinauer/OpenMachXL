#pragma once

#include "logic.hpp"
#include <map>
#include <optional>
#include <string>

namespace machxl {
enum class SimulationValue
{
    Low,
    High,
    Unknown,
    HighImpedance
};

// Values and expressions use original logical signal names and polarity.
// A null expression retains the corresponding source equation. next_state,
// when supplied, is the logical D next-state function, including T feedback.
struct SimulationRegisterModel
{
    bool input_register = false;
    std::optional<SimulationValue> power_up;
    std::optional<SimulationValue> reset_value;
    std::optional<SimulationValue> preset_value;
    ExprPtr next_state;
    ExprPtr clock;
    ExprPtr reset;
    ExprPtr preset;
    // The clock enable of a register: at a clock edge it takes its data
    // only if this was true before the edge. Null: at every edge.
    ExprPtr enable;
};
struct SimulationFitModel
{
    // Physical input pins with no declared source signal, such as default clocks.
    std::map<unsigned, std::string> implicit_inputs;
    std::map<std::string, SimulationRegisterModel> registers;
    std::map<std::string, ExprPtr> combinatorial;
    // The output enable of an output as the fit holds it. Without an entry
    // the equation of the source applies.
    std::map<std::string, ExprPtr> output_enable;
    // Whether the logic that reads an output sees its pin (true) or its
    // macrocell (false). Without an entry the rule of the simulator
    // applies: the pin of a combinatorial output, the storage of another.
    std::map<std::string, bool> pin_feedback;
    // Not empty: why the fitted device cannot be simulated.
    std::string unsupported;
};
}  // namespace machxl
