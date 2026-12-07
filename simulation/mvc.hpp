#pragma once

#include "bitsieve.hpp"

namespace bitsieve {

struct MvcEvaluation {
    std::size_t cover_size = 0;
    std::size_t uncovered_edges = 0;
    double objective = 0;

    bool feasible() const { return uncovered_edges == 0; }
};

MvcEvaluation evaluate_mvc(const Problem& problem, const StateVariable& state);
int run_mvc_problem(const Problem& problem, const std::vector<Run>& plan,
                    const std::filesystem::path& output, bool exported,
                    bool quiet, bool silent,
                    const std::filesystem::path& trace_path,
                    int cpu = -1, bool pinned = false);

} // namespace bitsieve
