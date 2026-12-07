#pragma once

#include "bitsieve.hpp"

#include <optional>

namespace bitsieve {

struct TimeBudget {
    std::string name;
    std::uint32_t milliseconds = 0;

    std::uint32_t iterations() const {
        return static_cast<std::uint32_t>(
            std::uint64_t(milliseconds) * 50000 / 7);
    }
};

struct CpuLocation {
    int cpu = -1;
    int package = -1;
    int core = -1;
};

struct BenchmarkOptions {
    std::filesystem::path input;
    std::filesystem::path output;
    std::string budgets;
    std::string families;
    std::string instances;
    std::optional<std::uint64_t> batch_seed;
    bool no_tabu = false;
    bool dry_run = false;
    bool affinity = true;
    bool silent = false;
};

const std::vector<TimeBudget>& time_budgets();
std::vector<int> core_first_order(const std::vector<CpuLocation>& locations);
int run_benchmarks(const BenchmarkOptions& options);
int run_mvc_benchmarks(const BenchmarkOptions& options);

} // namespace bitsieve
