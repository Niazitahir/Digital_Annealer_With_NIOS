#pragma once

#include "bitsieve.hpp"

#include <iomanip>
#include <sstream>

namespace bitsieve {

void check_output(const std::ostream& out);
std::vector<std::string> result_row(const Problem& problem, const Run& run,
                                    const Solver& solver);
std::string best_json_prefix(const Problem& problem, const Run& run,
                             const Solver& solver);
std::string json_string(const std::string& text);

template<typename T>
std::string number(const T& value) {
    std::ostringstream out;
    out << std::setprecision(17) << value;
    return out.str();
}

} // namespace bitsieve
