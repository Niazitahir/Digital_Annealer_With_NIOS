#include "results.hpp"
#include <map>
#include <stdexcept>

namespace bitsieve {
void check_output(const std::ostream& out) {
    if (!out) throw std::runtime_error("Output write failed");
}
std::vector<std::string> result_row(const Problem& p, const Run& r, const Solver& solver) {
    const auto& h = p.hyper;
    // Exact Python _BATCH_RESULT_FIELDS ordering comes from result_columns.csv.
    // Fixed-point and domain-legality columns stay empty, never falsely labelled.
    std::map<std::string, std::string> values{
        {"run", number(r.number)}, {"tabu_depth_index", number(r.depth_index)},
        {"start_index", number(r.start_index)}, {"tabu_depth", number(r.depth)},
        {"kind", r.kind}, {"one_probability", number(r.probability)},
        {"starting_active_one_count", number(r.start.count_ones())},
        {"instance_dir", p.instance_dir}, {"active_variable_count", number(h.active_variable_count)},
        {"engine_size", "2048"}, {"formulation", p.formulation},
        {"max_iterations", number(h.max_iterations)}, {"batch_seed", number(h.batch_seed)},
        {"hardware_random_seed", number(r.hardware_seed)}, {"starting_state_hex", r.start.hex()},
        {"global_min_known", h.global_min_known ? "True" : "False"},
        {"best_trial", number(solver.best_iteration())}, {"best_state_hex", solver.best_state().hex()},
        {"ising_energy", number(solver.best_energy())},
        {"hovering_energy", number(solver.best_energy() + h.qubo_constant)},
        {"status", "ok"}
    };
    std::ostringstream seed;
    seed << "0x" << std::hex << std::setw(8) << std::setfill('0') << r.hardware_seed;
    values["hardware_random_seed_hex"] = seed.str();
    std::vector<std::string> row;
    for (const auto& column : p.result_columns) row.push_back(values[column]);
    return row;
}

std::string best_json_prefix(const Problem& p, const Run& r, const Solver& solver) {
    std::ostringstream out;
    out << std::setprecision(17)
         << "{\"run\":" << r.number << ",\"trial\":" << solver.best_iteration()
         << ",\"state\":\"" << solver.best_state().hex()
         << "\",\"ising_energy\":" << solver.best_energy()
         << ",\"hovering_energy\":" << solver.best_energy() + p.hyper.qubo_constant
         << ",\"recomputed_ising_energy\":" << p.energy(solver.best_state())
         << ",\"tabu_depth\":" << r.depth << ",\"hardware_random_seed\":" << r.hardware_seed
         << ",\"numeric_mode\":\"float_fields_double_energy\"";
    return out.str();
}

std::string json_string(const std::string& text) {
    std::ostringstream out;
    out << '"';
    for (const unsigned char c : text) {
        if (c == '"' || c == '\\') out << '\\' << char(c);
        else if (c < 0x20) out << "\\u" << std::hex << std::setw(4) << std::setfill('0') << unsigned(c);
        else out << char(c);
    }
    out << '"';
    return out.str();
}
} // namespace bitsieve
