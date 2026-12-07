#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif
#include "benchmark.hpp"
#include "results.hpp"
#include "mvc.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <fstream>
#include <iostream>
#include <limits>
#include <map>
#include <mutex>
#include <set>
#include <stdexcept>
#include <system_error>
#include <thread>
#ifdef __linux__
#include <pthread.h>
#include <sched.h>
#endif

namespace bitsieve {
namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;
const std::vector<TimeBudget>& time_budgets() {
    static const std::vector<TimeBudget> budgets{
        {"10ms", 10}, {"50ms", 50}, {"100ms", 100}, {"250ms", 250},
        {"500ms", 500}, {"1s", 1000}, {"2s", 2000}, {"3s", 3000}, {"5s", 5000}};
    return budgets;
}

std::vector<int> core_first_order(const std::vector<CpuLocation>& locations) {
    std::map<std::pair<int, int>, std::vector<int>> cores;
    for (const auto& cpu : locations) cores[{cpu.package, cpu.core}].push_back(cpu.cpu);
    for (auto& entry : cores) std::sort(entry.second.begin(), entry.second.end());
    std::vector<int> order;
    for (std::size_t sibling = 0; order.size() < locations.size(); ++sibling)
        for (const auto& entry : cores)
            if (sibling < entry.second.size()) order.push_back(entry.second[sibling]);
    return order;
}

namespace {
double elapsed(Clock::time_point start) {
    return std::chrono::duration<double>(Clock::now() - start).count();
}
std::vector<std::string> names(const std::string& prefix, int first, int last, int width) {
    std::vector<std::string> result;
    for (int i = first; i <= last; ++i) {
        std::ostringstream out;
        out << prefix << std::setw(width) << std::setfill('0') << i;
        result.push_back(out.str());
    }
    return result;
}
std::vector<std::string> select_names(const std::string& argument,
                                    const std::vector<std::string>& available) {
    if (argument.empty()) return available;
    const auto requested = parse_csv_row(argument);
    std::set<std::string> selected;
    for (const auto& item : requested) {
        if (std::find(available.begin(), available.end(), item) == available.end())
            throw std::runtime_error("Unknown benchmark selection: " + item);
        if (!selected.insert(item).second) throw std::runtime_error("Duplicate selection: " + item);
    }
    if (selected.empty()) throw std::runtime_error("Empty benchmark selection");
    std::vector<std::string> result;
    for (const auto& item : available) if (selected.count(item)) result.push_back(item);
    return result;
}
bool contains_path(const fs::path& parent, const fs::path& child) {
    auto a = parent.begin(), b = child.begin();
    while (a != parent.end() && b != child.end() && *a == *b) { ++a; ++b; }
    return a == parent.end();
}
struct CpuInventory {
    std::vector<int> order;
    std::size_t physical_cores = 0;
    std::string note;
};
CpuInventory cpu_inventory() {
    CpuInventory result;
#ifdef __linux__
    cpu_set_t allowed;
    CPU_ZERO(&allowed);
    if (sched_getaffinity(0, sizeof(allowed), &allowed) != 0) {
        result.note = "Cannot read Linux CPU affinity; using the OS scheduler.";
        return result;
    }
    std::vector<CpuLocation> locations;
    std::set<std::pair<int, int>> cores;
    bool topology_known = true;
    for (int cpu = 0; cpu < CPU_SETSIZE; ++cpu) {
        if (!CPU_ISSET(cpu, &allowed)) continue;
        const auto base = fs::path("/sys/devices/system/cpu") / ("cpu" + number(cpu)) / "topology";
        int package = -1, core = -1;
        std::ifstream package_file(base / "physical_package_id"), core_file(base / "core_id");
        if (!(package_file >> package) || !(core_file >> core) || package < 0 || core < 0) {
            topology_known = false;
            break;
        }
        locations.push_back({cpu, package, core});
        cores.insert({package, core});
    }
    if (topology_known && !locations.empty()) {
        result.order = core_first_order(locations);
        result.physical_cores = cores.size();
    } else {
        result.note = "CPU topology unavailable; pinning in allowed logical CPU order.";
        for (int cpu = 0; cpu < CPU_SETSIZE; ++cpu)
            if (CPU_ISSET(cpu, &allowed)) result.order.push_back(cpu);
    }
#else
    result.note = "Core-first affinity is Linux-only; using the OS scheduler.";
#endif
    return result;
}
std::string pin_this_thread(int cpu) {
#ifdef __linux__
    cpu_set_t mask;
    CPU_ZERO(&mask);
    CPU_SET(cpu, &mask);
    const int error = pthread_setaffinity_np(pthread_self(), sizeof(mask), &mask);
    if (error) return std::error_code(error, std::generic_category()).message();
#else
    (void)cpu;
#endif
    return {};
}
struct Job { TimeBudget budget; std::string family; int cpu = -1; };

void solve_instance(const BenchmarkOptions& options, const Job& job,
                    const std::string& instance, bool pinned) {
    const auto started = Clock::now();
    const auto source = options.input / job.family / instance;
    const auto destination = options.output / job.budget.name / job.family / instance;
    // Load after affinity is set: each worker first-touches its own matrix pages.
    // No matrix, solver, PRNG, tabu state, or output stream is shared by workers.
    Problem p = Problem::load(source);
    p.hyper.max_iterations = job.budget.iterations();
    if (options.batch_seed) p.hyper.batch_seed = *options.batch_seed;
    if (p.hyper.random_start_count != 10 || p.hyper.tabu_depth_count != 10)
        throw std::runtime_error("Timed benchmarks require 10 random starts and 10 tabu depths");
    auto plan = make_plan(p);
    if (plan.size() != 110) throw std::runtime_error("Timed benchmarks require exactly 110 runs");
    // Draw the original plan first so the ablation uses exactly the same RNG
    // draws, starts and hardware seeds. Only the executed depths change.
    if (options.no_tabu) for (auto& run : plan) run.depth = 0;
    fs::create_directories(destination.parent_path());
    if (!fs::create_directory(destination))
        throw std::runtime_error("Result directory already exists: " + destination.string());
    std::ofstream batch(destination / "batch_results.csv");
    check_output(batch);
    write_csv_row(batch, p.result_columns);
    double best_energy = std::numeric_limits<double>::infinity(), search_seconds = 0;
    std::uint64_t best_found_iteration = 0;
    std::string best;
    const auto total_iterations = std::uint64_t(110) * p.hyper.max_iterations;
    const bool include_in_analysis = !(job.family == "m_12" && instance == "instance_066");
    const auto checkpoint = [&](std::size_t completed_runs) {
        std::ofstream json(destination / "best_run_result.json", std::ios::trunc);
        json << std::setprecision(17) << best
             << ",\"status\":\"" << (completed_runs == 110 ? "complete" : "running") << '"'
             << ",\"family\":" << json_string(job.family)
             << ",\"instance\":" << json_string(instance)
             << ",\"formulation\":" << json_string(p.formulation)
             << ",\"include_in_final_analysis\":" << (include_in_analysis ? "true" : "false")
             << ",\"active_variable_count\":" << p.hyper.active_variable_count
             << ",\"batch_seed\":" << p.hyper.batch_seed
             << ",\"tabu_mode\":\"" << (options.no_tabu ? "disabled" : "depth_sweep") << '"'
             << ",\"e_off_delta\":" << p.hyper.e_off_delta
             << ",\"qubo_constant\":" << p.hyper.qubo_constant
             << ",\"budget\":" << json_string(job.budget.name)
             << ",\"budget_seconds\":" << double(job.budget.milliseconds) / 1000
             << ",\"fpga_clock_hz\":50000000,\"cycles_per_iteration\":7"
             << ",\"timing_scope\":\"search_iterations_only\""
             << ",\"max_iterations\":" << p.hyper.max_iterations
             << ",\"runs\":110,\"completed_runs\":" << completed_runs
             << ",\"total_iterations\":" << total_iterations
             << ",\"completed_iterations\":" << completed_runs * std::uint64_t(p.hyper.max_iterations)
             << ",\"fpga_search_seconds\":" << double(total_iterations * 7) / 50000000
             << ",\"best_found_fpga_seconds\":" << double(best_found_iteration * 7) / 50000000
             << ",\"software_search_seconds\":" << search_seconds
             << ",\"software_total_seconds\":" << elapsed(started)
             << ",\"iterations_per_second\":"
             << (search_seconds > 0 ? double(completed_runs * std::uint64_t(p.hyper.max_iterations)) / search_seconds : 0)
             << ",\"assigned_logical_cpu\":" << job.cpu
             << ",\"affinity_applied\":" << (pinned ? "true" : "false") << "}\n";
        json.close(); check_output(json);
    };
    for (const auto& run : plan) {
        Solver solver(p, run.start, run.depth, run.hardware_seed);
        const auto run_started = Clock::now();
        // Same serial RTL step as single-instance mode; no per-step clocks or I/O.
        for (std::uint32_t i = 0; i < p.hyper.max_iterations; ++i) solver.step();
        search_seconds += elapsed(run_started);
        write_csv_row(batch, result_row(p, run, solver));
        batch.flush(); check_output(batch);
        const bool improved = solver.best_energy() < best_energy;
        if (improved) {
            best_energy = solver.best_energy();
            best = best_json_prefix(p, run, solver);
            best_found_iteration = (run.number - 1) * std::uint64_t(p.hyper.max_iterations) + solver.best_iteration();
        }
        if (run.number == plan.size()) {
            // A complete JSON is emitted only after all 110 CSV rows are closed.
            batch.close(); check_output(batch);
        }
        if (improved || run.number == plan.size()) checkpoint(run.number);
    }
}
} // namespace

int run_benchmarks(const BenchmarkOptions& options) {
    const auto input = fs::weakly_canonical(fs::absolute(options.input));
    const auto output = fs::weakly_canonical(fs::absolute(options.output));
    if (contains_path(input, output) || contains_path(output, input))
        throw std::runtime_error("Benchmark input and output roots must not overlap");
    const auto families = select_names(options.families, names("m_", 3, 12, 2));
    const auto instances = select_names(options.instances, names("instance_", 1, 100, 3));
    std::vector<std::string> available_budgets;
    for (const auto& budget : time_budgets()) available_budgets.push_back(budget.name);
    const auto selected_budgets = select_names(options.budgets, available_budgets);
    // Validate the entire selected inventory before any output or workers start.
    for (const auto& family : families) for (const auto& instance : instances) {
        const auto directory = input / family / instance;
        for (const auto* file : {"weights.csv", "init_local_fields.csv", "biases.csv",
                                 "hyperparameters.csv", "result_columns.csv"})
            if (!fs::is_regular_file(directory / file))
                throw std::runtime_error("Missing input file: " + (directory / file).string());
        for (const auto& budget : selected_budgets)
            if (fs::exists(output / budget / family / instance))
                throw std::runtime_error("Result directory exists; select a fresh --output root: " +
                                         (output / budget / family / instance).string());
    }
    const auto cpus = cpu_inventory();
    std::vector<Job> jobs;
    std::uint64_t iterations = 0;
    // Give longest-lived jobs the first physical cores, before short jobs use SMT.
    for (auto it = time_budgets().rbegin(); it != time_budgets().rend(); ++it) {
        if (std::find(selected_budgets.begin(), selected_budgets.end(), it->name) == selected_budgets.end()) continue;
        for (const auto& family : families) {
            const int cpu = options.affinity && !cpus.order.empty() ? cpus.order[jobs.size() % cpus.order.size()] : -1;
            jobs.push_back({*it, family, cpu});
            iterations += std::uint64_t(it->iterations()) * 110 * instances.size();
        }
    }
    if (!options.silent) {
        std::cout << "Parallel benchmark: workers=" << jobs.size() << " | result_directories="
                  << jobs.size() * instances.size() << " | runs/instance=110 | total_iterations=" << iterations << '\n';
        std::cout << "Tabu mode: " << (options.no_tabu ? "disabled (all 110 depths = 0)" : "depth sweep") << '\n';
        for (const auto& budget : time_budgets())
            if (std::find(selected_budgets.begin(), selected_budgets.end(), budget.name) != selected_budgets.end())
                std::cout << "  " << budget.name << ": iterations/run=" << budget.iterations()
                          << " FPGA search seconds=" << double(std::uint64_t(budget.iterations()) * 110 * 7) / 50000000 << '\n';
        if (!cpus.order.empty()) {
            std::cout << "Allowed logical CPUs=" << cpus.order.size() << " | physical cores=";
            if (cpus.physical_cores) std::cout << cpus.physical_cores;
            else std::cout << "unknown";
            std::cout << " | pinning=" << (!options.affinity ? "OS scheduler" :
                                          cpus.physical_cores ? "core-first" : "logical CPU order") << '\n';
        } else std::cout << "CPU topology unavailable | hardware_concurrency=" << std::thread::hardware_concurrency()
                         << " | pinning=OS scheduler\n";
        if (!cpus.note.empty()) std::cout << cpus.note << '\n';
        if (!cpus.order.empty() && jobs.size() > cpus.order.size())
            std::cout << "Workers exceed allowed logical CPUs; some workers share a logical CPU.\n";
        std::cout << "Live weight matrices: approximately " << jobs.size() * 16
                  << " MiB, plus loader, thread and allocator overhead.\n"
                  << "Output: " << output.string() << "\n" << std::flush;
    }
    if (options.dry_run) return 0;

    const auto started = Clock::now();
    std::mutex mutex;
    std::condition_variable changed;
    bool start = false, cancel = false;
    std::atomic<std::size_t> remaining{jobs.size()}, completed{0}, failed{0};
    std::vector<std::thread> workers;
    workers.reserve(jobs.size());
    try {
        for (const auto& job : jobs) workers.emplace_back([&, job] {
            {
                std::unique_lock<std::mutex> lock(mutex);
                changed.wait(lock, [&] { return start || cancel; });
                if (cancel) return;
            }
            try {
                bool pinned = false;
                if (job.cpu >= 0) {
                    const auto error = pin_this_thread(job.cpu);
                    pinned = error.empty();
                    if (!pinned) {
                        std::lock_guard<std::mutex> lock(mutex);
                        std::cerr << "Affinity warning (CPU " << job.cpu << "): " << error << '\n';
                    }
                }
                for (const auto& instance : instances) {
                    try {
                        solve_instance(options, job, instance, pinned);
                        ++completed;
                        if (!options.silent) {
                            std::lock_guard<std::mutex> lock(mutex);
                            std::cout << "Completed " << job.budget.name << '/' << job.family << '/' << instance
                                      << " | total=" << completed.load() << '/' << jobs.size() * instances.size()
                                      << " | elapsed_seconds=" << elapsed(started) << '\n' << std::flush;
                        }
                    } catch (const std::exception& error) {
                        ++failed;
                        std::lock_guard<std::mutex> lock(mutex);
                        std::cerr << "Failed " << job.budget.name << '/' << job.family << '/' << instance
                                  << ": " << error.what() << '\n';
                    }
                }
            } catch (const std::exception& error) {
                ++failed;
                std::lock_guard<std::mutex> lock(mutex);
                std::cerr << "Worker failed " << job.budget.name << '/' << job.family << ": " << error.what() << '\n';
            } catch (...) {
                ++failed;
                std::lock_guard<std::mutex> lock(mutex);
                std::cerr << "Worker failed with an unknown exception\n";
            }
            // Use the wait mutex to avoid losing the final completion notification.
            { std::lock_guard<std::mutex> lock(mutex); --remaining; }
            changed.notify_one();
        });
    } catch (...) {
        { std::lock_guard<std::mutex> lock(mutex); cancel = true; }
        changed.notify_all();
        for (auto& worker : workers) worker.join();
        throw;
    }
    {
        std::unique_lock<std::mutex> lock(mutex);
        start = true;
        changed.notify_all();
        while (remaining != 0) {
            if (!changed.wait_for(lock, std::chrono::seconds(30), [&] { return remaining == 0; }) && !options.silent)
                std::cout << "Progress: completed=" << completed.load() << " failed=" << failed.load()
                          << " active_workers=" << remaining.load() << " elapsed_seconds=" << elapsed(started)
                          << '\n' << std::flush;
        }
    }
    for (auto& worker : workers) worker.join();
    if (!options.silent)
        std::cout << "Benchmark finished: completed=" << completed.load() << " failed=" << failed.load()
                  << " wall_seconds=" << elapsed(started) << '\n';
    return failed == 0 && completed == jobs.size() * instances.size() ? 0 : 1;
}
int run_mvc_benchmarks(const BenchmarkOptions& options) {
    if (!options.budgets.empty() || !options.families.empty())
        throw std::runtime_error("MVC uses per-instance budgets, not UAV --budgets/--families");
    const auto input=fs::weakly_canonical(fs::absolute(options.input));
    const auto output=fs::weakly_canonical(fs::absolute(options.output));
    if(contains_path(input,output) || contains_path(output,input))
        throw std::runtime_error("MVC input and output roots must not overlap");
    std::vector<std::string> available;
    for(const auto& entry:fs::directory_iterator(input))
        if(entry.is_directory()) available.push_back(entry.path().filename().string());
    std::sort(available.begin(),available.end());
    const auto selected=select_names(options.instances,available);
    struct MvcJob {std::string instance; std::uint32_t iterations; int cpu=-1;};
    std::vector<MvcJob> jobs;
    // Full preflight is serial: at most one 16 MiB matrix lives during validation.
    for(const auto& name:selected) {
        auto p=Problem::load(input/name);
        if(!p.mvc.enabled) throw std::runtime_error("Non-MVC input: "+name);
        if(!p.mvc.budget_ns) {
            if(!options.silent) std::cout << "Skipping unbudgeted MVC input: " << name << '\n';
            continue;
        }
        if(p.hyper.random_start_count!=10 || p.hyper.tabu_depth_count!=10 ||
                std::uint64_t(p.hyper.max_iterations)*110 > p.mvc.budget_ns/140)
            throw std::runtime_error("MVC requires 110 runs within the exported FPGA budget: "+name);
        if(options.batch_seed) p.hyper.batch_seed=*options.batch_seed;
        if(make_plan(p).size()!=110) throw std::runtime_error("MVC needs exactly 110 runs");
        if(fs::exists(output/name)) throw std::runtime_error("Result directory exists; use a fresh output: "+(output/name).string());
        jobs.push_back({name,p.hyper.max_iterations,-1});
        if(!options.silent) std::cout << "  " << name << ": iterations/run=" << p.hyper.max_iterations
            << " budget=" << p.mvc.budget_source << " modeled_ms=" << double(p.hyper.max_iterations)*110*140/1e6
            << " reference_valid=" << p.mvc.reference_valid << '\n';
    }
    if(jobs.empty()) throw std::runtime_error("No budgeted MVC inputs selected");
    std::stable_sort(jobs.begin(),jobs.end(),[](const auto& a,const auto& b){return a.iterations>b.iterations;});
    const auto cpus=cpu_inventory();
    for(std::size_t i=0;i<jobs.size();++i)
        if(options.affinity && !cpus.order.empty()) jobs[i].cpu=cpus.order[i%cpus.order.size()];
    if(!options.silent) {
        std::cout << "MVC benchmark: workers=" << jobs.size() << " | result_directories=" << jobs.size()
            << " | runs/instance=110 | matrix_MiB=" << jobs.size()*16
            << " | physical_cores=" << cpus.physical_cores << " | allowed_logical_cpus=" << cpus.order.size() << '\n';
        std::cout << "Core-first placement uses SMT when workers exceed physical cores. " << cpus.note << '\n' << std::flush;
    }
    if(options.dry_run) return 0;
    std::mutex mutex;
    std::condition_variable changed;
    bool start=false,cancel=false;
    std::atomic<std::size_t> remaining{jobs.size()},failed{0};
    std::vector<std::thread> workers;
    workers.reserve(jobs.size());
    const auto started=Clock::now();
    try {
        for(const auto& job:jobs) workers.emplace_back([&,job] {
            { std::unique_lock<std::mutex> lock(mutex); changed.wait(lock,[&]{return start||cancel;}); if(cancel)return; }
            try {
                bool pinned=false;
                if(job.cpu>=0) {
                    const auto error=pin_this_thread(job.cpu); pinned=error.empty();
                    if(!pinned) { std::lock_guard<std::mutex> lock(mutex); std::cerr << "Affinity warning: " << error << '\n'; }
                }
                auto p=Problem::load(input/job.instance);
                if(options.batch_seed) p.hyper.batch_seed=*options.batch_seed;
                auto plan=make_plan(p);
                if(options.no_tabu) for(auto& run:plan) run.depth=0;
                run_mvc_problem(p,plan,output/job.instance,false,true,true,{},job.cpu,pinned);
                if(!options.silent) { std::lock_guard<std::mutex> lock(mutex); std::cout << "Completed MVC " << job.instance << '\n' << std::flush; }
            } catch(const std::exception& e) {
                ++failed; std::lock_guard<std::mutex> lock(mutex); std::cerr << "Failed MVC " << job.instance << ": " << e.what() << '\n';
            } catch(...) {
                ++failed; std::lock_guard<std::mutex> lock(mutex); std::cerr << "Failed MVC " << job.instance << ": unknown error\n";
            }
            {std::lock_guard<std::mutex> lock(mutex); --remaining;} changed.notify_one();
        });
    } catch(...) {
        {std::lock_guard<std::mutex> lock(mutex); cancel=true;} changed.notify_all();
        for(auto& worker:workers)worker.join();
        throw;
    }
    {
        std::unique_lock<std::mutex> lock(mutex); start=true; changed.notify_all();
        while(remaining) if(!changed.wait_for(lock,std::chrono::seconds(30),[&]{return remaining==0;}) && !options.silent)
            std::cout << "MVC progress: active_workers=" << remaining.load() << " failed=" << failed.load()
                << " wall_seconds=" << elapsed(started) << '\n' << std::flush;
    }
    for(auto& worker:workers)worker.join();
    return failed?1:0;
}
} // namespace bitsieve
