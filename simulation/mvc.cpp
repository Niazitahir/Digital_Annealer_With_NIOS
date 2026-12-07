#include "mvc.hpp"
#include "results.hpp"
#include <chrono>
#include <fstream>
#include <iostream>
#include <limits>
#include <map>
#include <optional>
#include <stdexcept>

namespace bitsieve {
namespace fs = std::filesystem;
namespace {
using Clock = std::chrono::steady_clock;
double seconds(Clock::time_point start) {
    return std::chrono::duration<double>(Clock::now()-start).count();
}
struct Candidate {
    StateVariable state;
    MvcEvaluation evaluation;
    Run run;
    std::uint32_t trial = 0;
    std::uint64_t elapsed_iterations = 0;
    double ising = 0;
    double recomputed_ising = 0;
    std::string origin = "rtl_run_best";
};
std::string candidate_json(const Candidate& c) {
    std::ostringstream out;
    out << std::setprecision(17) << "{\"state\":" << json_string(c.state.hex())
        << ",\"run\":" << c.run.number << ",\"trial\":" << c.trial
        << ",\"origin\":" << json_string(c.origin)
        << ",\"ising_energy\":" << c.ising << ",\"qubo_objective\":" << c.evaluation.objective
        << ",\"recomputed_ising_energy\":" << c.recomputed_ising
        << ",\"cover_size\":" << c.evaluation.cover_size
        << ",\"uncovered_edges\":" << c.evaluation.uncovered_edges
        << ",\"feasible\":" << (c.evaluation.feasible()?"true":"false")
        << ",\"tabu_depth\":" << c.run.depth << ",\"hardware_random_seed\":" << c.run.hardware_seed
        << ",\"best_found_fpga_seconds\":" << double(c.elapsed_iterations)*7/50000000
        << ",\"cover_vertices_1based\":[";
    bool first = true;
    for (std::size_t i=0;i<engine_count;++i) if(c.state.get_bit(i)) {
        if (!first) out << ',';
        out << i+1; first=false;
    }
    out << "]}";
    return out.str();
}
}

MvcEvaluation evaluate_mvc(const Problem& p, const StateVariable& state) {
    if (!p.mvc.enabled) throw std::runtime_error("Expected MVC problem");
    MvcEvaluation result;
    const auto n=p.hyper.active_variable_count;
    for(std::size_t i=0;i<engine_count;++i) {
        if (i>=n && state.get_bit(i)) throw std::runtime_error("MVC state sets unused bit");
        if (i>=n) continue;
        result.cover_size += state.get_bit(i);
        if (!state.get_bit(i)) for(std::size_t j=0;j<i;++j)
            result.uncovered_edges += !state.get_bit(j) && p.weights[i][j]!=0;
    }
    result.objective=double(result.cover_size)+p.mvc.penalty*result.uncovered_edges;
    return result;
}

int run_mvc_problem(const Problem& p, const std::vector<Run>& plan, const fs::path& output,
                    bool exported, bool quiet, bool silent, const fs::path& trace_path,
                    int cpu, bool pinned) {
    if (!p.mvc.enabled || plan.empty()) throw std::runtime_error("MVC requires an MVC input and nonempty plan");
    // Do not alter the kernel, its RNG, or its best-energy retention policy.
    // Only feasible run-best snapshots are eligible as benchmark solutions.
    // The explicitly supplied initial state is a known baseline at time zero.
    const auto started=Clock::now();
    if(!output.parent_path().empty()) fs::create_directories(output.parent_path());
    if (!fs::create_directory(output)) throw std::runtime_error("MVC result directory exists: "+output.string());
    std::ofstream batch(output/"batch_results.csv"); check_output(batch);
    write_csv_row(batch,p.result_columns);
    std::ofstream trace;
    if (!trace_path.empty()) {
        if (!trace_path.parent_path().empty()) fs::create_directories(trace_path.parent_path());
        trace.open(trace_path); check_output(trace);
        trace << "run,iteration,current_state_hex,flipped_bit_index,delta_e,e_off_delta,e_off,ising_energy,qubo_objective\n";
        trace << std::setprecision(17);
    }
    Candidate initial;
    initial.state=p.starting_state; initial.evaluation=evaluate_mvc(p,initial.state);
    initial.ising=initial.recomputed_ising=p.energy(initial.state); initial.run.number=0; initial.origin="provided_initial_state";
    std::optional<Candidate> best, raw_best;
    if (initial.evaluation.feasible()) best=initial;
    std::optional<std::uint64_t> first_hit;
    const auto reaches_reference=[&](const Candidate& c) {
        return p.mvc.reference_valid && c.evaluation.feasible() &&
            c.evaluation.cover_size<=static_cast<std::size_t>(p.mvc.reference_optimum);
    };
    if (best && reaches_reference(*best)) first_hit=0;
    const auto total_iterations=std::uint64_t(plan.size())*p.hyper.max_iterations;
    double search_seconds=0;
    const auto checkpoint=[&](std::size_t completed) {
        const auto& winner=best?*best:*raw_best;
        auto prefix=candidate_json(winner); prefix.pop_back();
        std::ofstream json(output/"best_run_result.json",std::ios::trunc);
        json << std::setprecision(17) << prefix
            << ",\"status\":" << json_string(completed==plan.size()?"complete":"running")
            << ",\"problem_type\":\"mvc\",\"selection_scope\":\"feasible_rtl_run_best_or_provided_initial_state\""
            << ",\"numeric_mode\":\"float_fields_double_energy\""
            << ",\"active_variable_count\":" << p.hyper.active_variable_count
            << ",\"edge_count\":" << p.mvc.edge_count << ",\"penalty\":" << p.mvc.penalty
            << ",\"qubo_constant\":" << p.hyper.qubo_constant
            << ",\"instance_source\":" << json_string(p.instance_dir)
            << ",\"batch_seed\":" << p.hyper.batch_seed << ",\"e_off_delta\":" << p.hyper.e_off_delta
            << ",\"max_iterations\":" << p.hyper.max_iterations << ",\"runs\":" << plan.size()
            << ",\"completed_runs\":" << completed << ",\"total_iterations\":" << total_iterations
            << ",\"completed_iterations\":" << completed*std::uint64_t(p.hyper.max_iterations)
            << ",\"budget_ns\":" << p.mvc.budget_ns << ",\"budget_source\":" << json_string(p.mvc.budget_source)
            << ",\"fpga_clock_hz\":50000000,\"cycles_per_iteration\":7,\"timing_scope\":\"search_iterations_only\""
            << ",\"fpga_search_seconds\":" << double(total_iterations)*7/50000000
            << ",\"within_exported_budget\":" << (p.mvc.budget_ns && total_iterations<=p.mvc.budget_ns/140?"true":"false")
            << ",\"software_search_seconds\":" << search_seconds
            << ",\"software_total_seconds\":" << seconds(started)
            << ",\"assigned_logical_cpu\":" << cpu << ",\"affinity_applied\":" << (pinned?"true":"false")
            << ",\"cover_lower_bound\":" << p.mvc.cover_lower_bound
            << ",\"reference_optimum_published\":" << p.mvc.reference_optimum
            << ",\"reference_valid\":" << (p.mvc.reference_valid?"true":"false")
            << ",\"da_cover_published\":" << p.mvc.da_cover << ",\"da_time_ms\":" << p.mvc.da_time_ms
            << ",\"nov_cover\":" << p.mvc.nov_cover << ",\"nov_time_ms\":" << p.mvc.nov_time_ms
            << ",\"reference_reached\":" << (first_hit?"true":"false")
            << ",\"first_reference_hit_fpga_seconds\":" << (first_hit?number(double(*first_hit)*7/50000000):"null")
            << ",\"best_penalized\":" << (raw_best?candidate_json(*raw_best):"null") << "}\n";
        json.close(); check_output(json);
    };
    for (std::size_t index=0; index<plan.size(); ++index) {
        const auto& r=plan[index];
        Solver solver(p,r.start,r.depth,r.hardware_seed,exported);
        const auto run_started=Clock::now();
        for(std::uint64_t i=0;i<p.hyper.max_iterations;++i) {
            const auto iteration=solver.step();
            if(!quiet) std::cout << "run=" << r.number << " iteration=" << iteration.number
                << " state=" << solver.state().hex() << " flipped=" << iteration.flipped_bit
                << " delta_E=" << iteration.delta_e << " E_off_delta=" << p.hyper.e_off_delta
                << " E_off=" << iteration.e_off << " Ising=" << iteration.ising_energy
                << " MVC_objective=" << iteration.ising_energy+p.hyper.qubo_constant << '\n';
            if(trace.is_open()) trace << r.number << ',' << iteration.number << ',' << solver.state().hex()
                << ',' << iteration.flipped_bit << ',' << iteration.delta_e << ',' << p.hyper.e_off_delta
                << ',' << iteration.e_off << ',' << iteration.ising_energy
                << ',' << iteration.ising_energy+p.hyper.qubo_constant << '\n';
        }
        search_seconds+=seconds(run_started);
        Candidate c;
        c.state=solver.best_state(); c.evaluation=evaluate_mvc(p,c.state);
        c.run=r; c.trial=solver.best_iteration(); c.ising=solver.best_energy(); c.recomputed_ising=p.energy(c.state);
        c.elapsed_iterations=std::uint64_t(index)*p.hyper.max_iterations+c.trial;
        if(!raw_best || c.ising<raw_best->ising) raw_best=c;
        if(c.evaluation.feasible() && (!best || c.evaluation.cover_size<best->evaluation.cover_size)) best=c;
        if(!first_hit && reaches_reference(c)) first_hit=c.elapsed_iterations;
        std::map<std::string,std::string> values{
            {"run",number(r.number)},{"tabu_depth_index",number(r.depth_index)},{"start_index",number(r.start_index)},
            {"tabu_depth",number(r.depth)},{"kind",r.kind},{"one_probability",number(r.probability)},
            {"starting_state_hex",r.start.hex()},{"hardware_random_seed",number(r.hardware_seed)},
            {"batch_seed",number(p.hyper.batch_seed)},{"active_variable_count",number(p.hyper.active_variable_count)},
            {"max_iterations",number(p.hyper.max_iterations)},{"best_trial",number(c.trial)},{"best_state_hex",c.state.hex()},
            {"ising_energy",number(c.ising)},{"qubo_objective",number(c.evaluation.objective)},
            {"cover_size",number(c.evaluation.cover_size)},{"uncovered_edges",number(c.evaluation.uncovered_edges)},
            {"feasible",c.evaluation.feasible()?"True":"False"},
            {"best_penalized_trial",number(c.trial)},{"best_penalized_state_hex",c.state.hex()},
            {"best_penalized_ising_energy",number(solver.best_energy())},
            {"best_penalized_objective",number(solver.best_energy()+p.hyper.qubo_constant)},
            {"best_penalized_cover_size",number(c.evaluation.cover_size)},
            {"best_penalized_uncovered_edges",number(c.evaluation.uncovered_edges)},
            {"best_found_fpga_seconds",number(double(c.elapsed_iterations)*7/50000000)},
            {"first_reference_hit_fpga_seconds",first_hit?number(double(*first_hit)*7/50000000):""},{"status","ok"}
        };
        std::vector<std::string> row;
        for(const auto& key:p.result_columns) row.push_back(values[key]);
        write_csv_row(batch,row); batch.flush(); check_output(batch);
        if(index+1==plan.size()) {batch.close();check_output(batch);}
        checkpoint(index+1);
        if(!silent) std::cout << "run=" << r.number << '/' << plan.size() << " tabu=" << r.depth
            << " cover=" << c.evaluation.cover_size << " uncovered=" << c.evaluation.uncovered_edges << '\n';
    }
    if(trace.is_open()) { trace.close(); check_output(trace); }
    return 0;
}
} // namespace bitsieve
