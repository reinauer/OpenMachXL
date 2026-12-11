#include "fitter_mach5_simulation.hpp"

#include "simulation_products.hpp"
#include <set>
#include <utility>

namespace machxl {

void build_mach5_simulation_model(FuseImage& image, const Design& design, const std::vector<std::string>& inputs,
                                  const std::vector<Mach5SimulationSignal>& signals)
{
    using Function = Mach5SimulationSignal::Function;
    std::set<std::string> low;
    if (design.declared)
        for (const auto& pin : design.declared->pins)
            if (pin.inverted)
                low.insert(pin.name);
    // The sum of the product terms. A literal reads the pin level of its
    // signal: the complement of a signal that is declared active low.
    const auto cover = [&](const Function& function) {
        auto sum = make_constant(false);
        for (const auto& term : function.terms) {
            if (term.size() != inputs.size())
                throw LogicError("a product term of the MACH 5 fit does not match the inputs of its PLA");
            auto product = make_constant(true);
            for (std::size_t i = 0; i < term.size(); ++i) {
                if (term[i] == '-')
                    continue;
                auto literal = make_identifier(inputs[i]);
                if ((term[i] == '0') != (low.count(inputs[i]) != 0))
                    literal = make_not(std::move(literal));
                product = make_binary(ExprKind::And, std::move(product), std::move(literal));
            }
            sum = make_binary(ExprKind::Or, std::move(sum), std::move(product));
        }
        return sum;
    };
    // The pin level of a function; one that the design does not have is
    // false.
    const auto level = [&](const Function& function) {
        return function.inverted ? make_not(cover(function)) : cover(function);
    };
    auto& model = image.simulation_model;
    model       = {};
    for (const auto& signal : signals) {
        const bool negative = low.count(signal.name) != 0;
        auto data           = level(signal.data);
        if (signal.exclusive.present)
            data = signal.data.inverted
                       ? make_not(make_binary(ExprKind::Xor, cover(signal.data), cover(signal.exclusive)))
                       : make_binary(ExprKind::Xor, cover(signal.data), cover(signal.exclusive));
        if (negative)
            data = make_not(std::move(data));
        model.output_enable[signal.name] =
            signal.output_enable.present ? level(signal.output_enable) : make_constant(true);
        // An output without an enable shows the same value at both places.
        model.pin_feedback[signal.name] = signal.output_enable.present && signal.pad_read;
        if (signal.output_enable.present && signal.pad_read && signal.cell_read && model.unsupported.empty())
            model.unsupported = signal.name +
                                ": the simulation cannot tell the logic that reads the macrocell of an "
                                "output with an enable from the logic that reads its pin";
        if (!signal.storage) {
            model.combinatorial[signal.name] = std::move(data);
            continue;
        }
        auto& storage        = model.registers[signal.name];
        storage.next_state   = std::move(data);
        storage.clock        = level(signal.clock);
        storage.reset        = level(signal.reset);
        storage.preset       = level(signal.preset);
        if (signal.enable.present)
            storage.enable = level(signal.enable);
        storage.power_up     = simulation_bit(negative);
        storage.reset_value  = simulation_bit(negative);
        storage.preset_value = simulation_bit(!negative);
    }
    validate_requested_power_up(model, design.declared ? *design.declared : design);
}

}  // namespace machxl
