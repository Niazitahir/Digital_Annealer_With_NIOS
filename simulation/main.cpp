#include "bitsieve.hpp"
#include "results.hpp"
#include "benchmark.hpp"
#include "mvc.hpp"

#include <chrono>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <map>
#include <sstream>
#include <stdexcept>

namespace fs = std::filesystem;
using namespace bitsieve;
namespace {
std::uint64_t uint_arg(const std::string& text, std::uint64_t max) {
    std::size_t used = 0;
    if (text.empty() || text[0] == '-') throw std::runtime_error("Invalid unsigned argument: " + text);
    const auto value = std::stoull(text, &used, text.substr(0, 2) == "0x" ? 16 : 10);
    if (used != text.size() || value > max) throw std::runtime_error("Argument out of range: " + text);
    return value;
}
void write_best(const fs::path& directory, const Problem& p, const Run& r,
                const Solver& solver, const std::vector<std::string>& row) {
    // Flush a recoverable checkpoint whenever a run improves the global best.
    std::ofstream csv(directory / "best_result.csv", std::ios::trunc);
    write_csv_row(csv, p.result_columns);
    write_csv_row(csv, row);
    csv.flush(); check_output(csv);
    std::ofstream json(directory / "best_run_result.json", std::ios::trunc);
    json << best_json_prefix(p, r, solver) << "}\n";
    json.flush(); check_output(json);
}
}

int main(int argc, char** argv) try {
    std::ios::sync_with_stdio(false);
    std::cout << std::setprecision(12);
    fs::path input, output = "results", plan_path, trace_path;
    bool single = false, quiet = false, silent = false;
    bool parallel = false, benchmark_option = false;
    bool mvc_parallel = false, output_given = false;
    BenchmarkOptions benchmark;
    std::map<std::string, std::string> overrides;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--help" || arg == "-h") {
            std::cout << "BitSieve: 2048-engine floating-point RTL algorithm model\n"
                "  bitsieve --input DIR [--output DIR] [--single | --plan FILE]\n"
                "  Default: 10 distinct tabu depths x (10 probability-swept starts + all ones).\n"
                "  --quiet              omit iteration output; retain run summaries\n"
                "  --silent             omit all normal console output\n"
                "  --trace FILE         stream iteration CSV (including lane 0/127 PRNG values)\n"
                "  --iterations N       override max_iterations for every run\n"
                "  --batch-seed N       replay native sweep (decimal or 0x...)\n"
                "  --seed N             override hardware seed for --single\n"
                "  --tabu-depth N       override depth for --single (0..2047)\n"
                "  --state HEX          override state for --single; recompute fields/energy\n"
                "\nParallel timed FPGA benchmarks (opt-in):\n"
                "  bitsieve --parallel-benchmarks --input input --output results/timed\n"
                "  90 OS workers: 9 time budgets x 10 families; 100 instances/family.\n"
                "  Saves only batch_results.csv and best_run_result.json per instance.\n"
                "  --no-tabu            force depth 0 in all 110 runs; preserve starts/seeds\n"
                "  --dry-run            validate inventory and print workload; do not execute\n"
                "  --budgets LIST       subset, e.g. 10ms,50ms,100ms,250ms,500ms,1s,2s,3s,5s\n"
                "  --families LIST      subset, e.g. m_03,m_12 (default m_03 through m_12)\n"
                "  --instances LIST     subset, e.g. instance_001,instance_066 (default all 100)\n"
                "  --no-affinity        let the OS place workers; Linux defaults to core-first\n"
                "  --batch-seed N       same reproducible 110-run plan across all time budgets\n"
                "  --silent             omit progress; errors still appear on stderr\n"
                "  Use a fresh output directory; existing result folders are never overwritten.\n";
            std::cout << "\nMVC benchmark (opt-in; one worker per eligible instance):\n"
                "  bitsieve --mvc-benchmarks --input input/MVC --output results/MVC\n"
                "  Uses each exported DA/supplementary budget across 110 runs.\n"
                "  Supports --dry-run, --instances LIST, --batch-seed, --no-tabu, --no-affinity.\n"
                "  MVC --input DIR also supports the existing single-instance options.\n";
            return 0;
        }
        if (arg == "--single") { single = true; continue; }
        if (arg == "--parallel-benchmarks") { parallel = true; continue; }
        if (arg == "--mvc-benchmarks") { mvc_parallel = true; continue; }
        if (arg == "--no-tabu") { benchmark.no_tabu = benchmark_option = true; continue; }
        if (arg == "--dry-run") { benchmark.dry_run = benchmark_option = true; continue; }
        if (arg == "--no-affinity") { benchmark.affinity = false; benchmark_option = true; continue; }
        if (arg == "--quiet") { quiet = true; continue; }
        if (arg == "--silent") { quiet = silent = true; continue; }
        if (i + 1 == argc) throw std::runtime_error("Missing value for " + arg);
        const std::string value = argv[++i];
        if (arg == "--input") input = value;
        else if (arg == "--output") { output = value; output_given = true; }
        else if (arg == "--plan") plan_path = value;
        else if (arg == "--trace") trace_path = value;
        else if (arg == "--budgets" || arg == "--families" || arg == "--instances") {
            if (value.empty()) throw std::runtime_error("Empty value for " + arg);
            benchmark_option = true;
            if (arg == "--budgets") benchmark.budgets = value;
            else if (arg == "--families") benchmark.families = value;
            else benchmark.instances = value;
        }
        else if (arg == "--iterations" || arg == "--batch-seed" || arg == "--seed" ||
                 arg == "--tabu-depth" || arg == "--state") overrides[arg] = value;
        else throw std::runtime_error("Unknown option: " + arg);
    }
    if (mvc_parallel && parallel) throw std::runtime_error("Select either UAV or MVC benchmarks");
    if (mvc_parallel && input.empty()) input = "input/MVC";
    if (mvc_parallel && !output_given) output = "results/MVC";
    if (input.empty()) throw std::runtime_error("--input DIR is required; see --help");
    if (benchmark_option && !parallel && !mvc_parallel) throw std::runtime_error("Benchmark options require --parallel-benchmarks or --mvc-benchmarks");
    if (parallel || mvc_parallel) {
        if (single || !plan_path.empty() || !trace_path.empty() || overrides.count("--iterations") ||
            overrides.count("--seed") || overrides.count("--state") || overrides.count("--tabu-depth"))
            throw std::runtime_error("Parallel benchmarks cannot use --single, --plan, --trace, --iterations, --seed, --state or --tabu-depth");
        benchmark.input = input;
        benchmark.output = output;
        benchmark.silent = silent;
        if (overrides.count("--batch-seed")) benchmark.batch_seed = uint_arg(overrides["--batch-seed"], UINT64_MAX);
        if(mvc_parallel) return run_mvc_benchmarks(benchmark);
        return run_benchmarks(benchmark);
    }
    if (single && !plan_path.empty()) throw std::runtime_error("--single and --plan are mutually exclusive");
    if (!single && (overrides.count("--seed") || overrides.count("--state") || overrides.count("--tabu-depth")))
        throw std::runtime_error("--seed, --state and --tabu-depth require --single");
    const auto started = std::chrono::steady_clock::now();
    Problem p = Problem::load(input);
    if (overrides.count("--iterations")) p.hyper.max_iterations = static_cast<std::uint32_t>(uint_arg(overrides["--iterations"], UINT32_MAX));
    if (p.hyper.max_iterations == 0) throw std::runtime_error("iterations must be >= 1");
    if (overrides.count("--batch-seed")) p.hyper.batch_seed = uint_arg(overrides["--batch-seed"], UINT64_MAX);
    std::vector<Run> plan;
    if (single) {
        Run r;
        r.depth = overrides.count("--tabu-depth") ? uint_arg(overrides["--tabu-depth"], 2047) : p.hyper.tabu_depth;
        r.hardware_seed = overrides.count("--seed") ? static_cast<std::uint32_t>(uint_arg(overrides["--seed"], UINT32_MAX)) : p.hyper.random_seed;
        r.start = overrides.count("--state") ? StateVariable::from_hex(overrides["--state"]) : p.starting_state;
        r.probability = double(r.start.count_ones()) / double(p.hyper.active_variable_count);
        plan.push_back(r);
    } else plan = plan_path.empty() ? make_plan(p) : load_plan(plan_path, p);
    if(p.mvc.enabled) return run_mvc_problem(p,plan,output,single && !overrides.count("--state"),quiet,silent,trace_path);
    fs::create_directories(output);
    save_plan(output / "run_plan.csv", plan);
    std::ofstream batch(output / "batch_results.csv");
    check_output(batch);
    write_csv_row(batch, p.result_columns);
    std::ofstream trace;
    if (!trace_path.empty()) {
        if (!trace_path.parent_path().empty()) fs::create_directories(trace_path.parent_path());
        trace.open(trace_path);
        check_output(trace);
        trace << "run,iteration,current_state_hex,flipped_bit_index,delta_e,e_off_delta,e_off_before,e_off,ising_energy,hovering_energy,rng_lane_0,rng_lane_127,rng_state_hex,tabu_mask_hex\n";
        trace << std::setprecision(17);
    }
    if (!silent) std::cout << "2048 engines | active=" << p.hyper.active_variable_count
        << " | runs=" << plan.size() << " | iterations/run=" << p.hyper.max_iterations
        << " | batch_seed=" << p.hyper.batch_seed << " | E_off_delta=" << p.hyper.e_off_delta << '\n';
    double global_best = std::numeric_limits<double>::infinity();
    std::size_t best_run = 0;
    double search_seconds = 0;
    for (const auto& r : plan) {
        const bool exported = single && !overrides.count("--state");
        Solver solver(p, r.start, r.depth, r.hardware_seed, exported);
        const auto run_started = std::chrono::steady_clock::now();
        // uint64_t loop avoids wraparound when max_iterations == UINT32_MAX.
        for (std::uint64_t i = 0; i < p.hyper.max_iterations; ++i) {
            const auto iteration = solver.step();
            if (!quiet || trace.is_open()) {
                const auto state = solver.state().hex();
                if (!quiet) std::cout << "run=" << r.number << " iteration=" << iteration.number
                    << " state=" << state << " flipped=" << iteration.flipped_bit
                    << " delta_E=" << iteration.delta_e << " E_off_delta=" << p.hyper.e_off_delta
                    << " E_off=" << iteration.e_off_before << "->" << iteration.e_off
                    << " Ising=" << iteration.ising_energy
                    << " hovering=" << iteration.ising_energy + p.hyper.qubo_constant << '\n';
                if (trace.is_open()) trace << r.number << ',' << iteration.number << ',' << state << ','
                    << iteration.flipped_bit << ',' << iteration.delta_e << ',' << p.hyper.e_off_delta << ','
                    << iteration.e_off_before << ',' << iteration.e_off << ',' << iteration.ising_energy << ','
                    << iteration.ising_energy + p.hyper.qubo_constant << ',' << solver.random().lane(0) << ','
                    << solver.random().lane(127) << ',' << solver.random().hex() << ','
                    << StateVariable(solver.tabu().bits()).hex() << '\n';
            }
        }
        const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - run_started).count();
        search_seconds += seconds;
        const auto row = result_row(p, r, solver);
        write_csv_row(batch, row);
        batch.flush(); check_output(batch);
        if (solver.best_energy() < global_best) {
            global_best = solver.best_energy(); best_run = r.number;
            write_best(output, p, r, solver, row);
        }
        if (!silent) std::cout << "run=" << r.number << '/' << plan.size() << " tabu=" << r.depth
            << " seed=" << r.hardware_seed << " best_trial=" << solver.best_iteration()
            << " Ising=" << solver.best_energy() << " hovering=" << solver.best_energy() + p.hyper.qubo_constant
            << " seconds=" << seconds << '\n';
    }
    if (trace.is_open()) { trace.flush(); check_output(trace); }
    const double total_seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
    const auto iterations = std::uint64_t(plan.size()) * p.hyper.max_iterations;
    std::ofstream timing(output / "timing.json");
    timing << std::setprecision(17) << "{\"runs\":" << plan.size() << ",\"iterations\":" << iterations
           << ",\"search_seconds\":" << search_seconds << ",\"total_seconds\":" << total_seconds
           << ",\"iterations_per_second\":" << (search_seconds > 0 ? double(iterations) / search_seconds : 0) << "}\n";
    timing.flush(); check_output(timing);
    if (!silent) std::cout << "Best run=" << best_run << " Ising=" << global_best
        << " hovering=" << global_best + p.hyper.qubo_constant << " | " << iterations
        << " iterations in " << search_seconds << " search seconds (total=" << total_seconds
        << ") | " << fs::absolute(output).string() << '\n';
    return 0;
} catch (const std::exception& e) {
    std::cerr << "BitSieve error: " << e.what() << '\n';
    return 1;
}
