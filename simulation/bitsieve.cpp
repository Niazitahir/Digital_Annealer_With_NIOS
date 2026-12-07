#include "bitsieve.hpp"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <iomanip>
#include <limits>
#include <map>
#include <numeric>
#include <random>
#include <set>
#include <sstream>
#include <stdexcept>

namespace bitsieve {
namespace {
// Avoid constructing/allocating an error string on successful hot-path checks.
void require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}
void require(bool ok, const std::string& message) {
    if (!ok) throw std::runtime_error(message);
}
std::string trim(std::string s) {
    const auto a = s.find_first_not_of(" \t\r\n");
    return a == std::string::npos ? "" : s.substr(a, s.find_last_not_of(" \t\r\n") - a + 1);
}
std::uint64_t integer(const std::string& s, std::uint64_t maximum) {
    std::size_t used = 0;
    require(!s.empty() && s[0] != '-', "Invalid unsigned integer: " + s);
    const auto value = std::stoull(s, &used, s.size() > 2 && s.substr(0, 2) == "0x" ? 16 : 10);
    require(used == s.size() && value <= maximum, "Integer out of range: " + s);
    return value;
}
double real(const std::string& s) {
    std::size_t used = 0;
    const double value = std::stod(s, &used);
    require(used == s.size() && std::isfinite(value), "Invalid finite number: " + s);
    return value;
}
float coefficient(const std::string& s) {
    const double value = real(s);
    require(std::abs(value) <= std::numeric_limits<float>::max(), "Coefficient exceeds float range");
    return static_cast<float>(value);
}
auto read_rows(const std::filesystem::path& path) {
    std::ifstream file(path);
    require(bool(file), "Cannot open " + path.string());
    std::vector<std::vector<std::string>> rows;
    std::string line;
    while (std::getline(file, line)) {
        if (rows.empty() && line.substr(0, 3) == "\xEF\xBB\xBF") line.erase(0, 3);
        if (!trim(line).empty()) rows.push_back(parse_csv_row(line));
    }
    require(file.eof(), "Read failed: " + path.string());
    return rows;
}
std::vector<float> read_vector(const std::filesystem::path& path, std::size_t n,
                               bool require_unused_zero = true) {
    const auto rows = read_rows(path);
    std::vector<float> values;
    for (const auto& row : rows) for (const auto& cell : row) values.push_back(coefficient(cell));
    require(values.size() == n || values.size() == engine_count,
            path.string() + " must contain active_variable_count or 2048 entries");
    values.resize(engine_count, 0);
    // COMPRESSION TEST: Folded MIF rows retain the values programmed into all
    // 2048 physical engines, although only the active prefix can become a
    // candidate. Matsubara inputs retain the original inactive-zero check.
    if (require_unused_zero)
        for (std::size_t i = n; i < engine_count; ++i)
            require(values[i] == 0, "Unused local fields/biases must be zero");
    return values;
}
}

std::vector<std::string> parse_csv_row(const std::string& line) {
    std::vector<std::string> result;
    std::string cell;
    bool quoted = false;
    for (std::size_t i = 0; i < line.size(); ++i) {
        const char c = line[i];
        if (c == '"') {
            if (quoted && i + 1 < line.size() && line[i + 1] == '"') { cell += '"'; ++i; }
            else quoted = !quoted;
        } else if (c == ',' && !quoted) { result.push_back(trim(cell)); cell.clear(); }
        else cell += c;
    }
    require(!quoted, "Unterminated quoted CSV field");
    result.push_back(trim(cell));
    return result;
}
void write_csv_row(std::ostream& out, const std::vector<std::string>& fields) {
    for (std::size_t i = 0; i < fields.size(); ++i) {
        if (i) out << ',';
        const auto& f = fields[i];
        if (f.find_first_of(",\"\r\n") == std::string::npos) out << f;
        else {
            out << '"';
            for (char c : f) { if (c == '"') out << '"'; out << c; }
            out << '"';
        }
    }
    out << '\n';
}

std::string StateVariable::hex() const {
    constexpr char digits[] = "0123456789abcdef";
    std::string s(engine_count / 4, '0');
    for (std::size_t i = 0; i < s.size(); ++i) {
        unsigned nibble = 0;
        for (std::size_t b = 0; b < 4; ++b) nibble |= unsigned(bits_[4 * i + b]) << b;
        s[s.size() - 1 - i] = digits[nibble];
    }
    return s;
}
StateVariable StateVariable::from_hex(std::string s) {
    if (s.substr(0, 2) == "0x" || s.substr(0, 2) == "0X") s.erase(0, 2);
    require(!s.empty() && s.size() <= engine_count / 4, "State needs 1..512 hexadecimal digits");
    StateVariable state;
    for (std::size_t i = 0; i < s.size(); ++i) {
        const char c = s[s.size() - 1 - i];
        const unsigned n = c >= '0' && c <= '9' ? c - '0' :
                           c >= 'a' && c <= 'f' ? c - 'a' + 10 :
                           c >= 'A' && c <= 'F' ? c - 'A' + 10 : 16;
        require(n < 16, "State contains a non-hexadecimal character");
        for (std::size_t b = 0; b < 4; ++b) state.set_bit(4 * i + b, (n >> b) & 1);
    }
    return state;
}

// COMPRESSION TEST: Previous bitmap rank/popcount implementation is retained
// in the commented block below as an experiment reference.
/*
std::size_t CompressedRow::popcount(std::uint32_t value) {
    ...
}
void CompressedRow::configure(...) {
    ...
}
float CompressedRow::weight(std::size_t column) const {
    ...
}
*/
void CompressedRow::configure(const std::vector<std::uint16_t>& columns,
                              const std::vector<float>& values) {
    require(columns.size() == compressed_weight_count,
            "Compressed column row must contain 256 entries");
    require(values.size() == compressed_weight_count,
            "Compressed row must contain 256 values");
    std::copy(columns.begin(), columns.end(), columns_.begin());
    std::copy(values.begin(), values.end(), values_.begin());

    retained_count_ = 0;
    std::uint16_t previous = 0;
    bool tail = false;
    for (std::size_t slot = 0; slot < columns_.size(); ++slot) {
        const auto source_column = columns_[slot];
        if (source_column == invalid_compressed_column) {
            require(values_[slot] == 0,
                    "Unused compressed column slot must contain weight zero");
            tail = true;
            continue;
        }
        require(!tail, "Compressed column entries must precede unused slots");
        require(source_column < engine_count,
                "Compressed source column exceeds 2047");
        if (retained_count_) require(source_column > previous,
                                    "Compressed source columns must be unique and sorted");
        previous = source_column;
        ++retained_count_;
    }
}
float CompressedRow::weight(std::size_t column) const {
    if (column >= engine_count) return 0;
    // COMPRESSION TEST: This is the direct FPGA-shaped lookup. Hardware can
    // compare all 256 column tags with the winner index in parallel.
    for (std::size_t slot = 0; slot < columns_.size(); ++slot) {
        if (columns_[slot] == invalid_compressed_column) break;
        if (columns_[slot] == column) return values_[slot];
    }
    return 0;
}

void SelectorRandom::reset(std::uint32_t seed) {
    for (std::size_t i = 0; i < lanes_.size(); ++i)
        lanes_[i] = LFSR16(selector_lane_seed(seed, static_cast<std::uint32_t>(i)));
}
void SelectorRandom::advance() { for (auto& lane : lanes_) lane.next(); }
std::string SelectorRandom::hex() const {
    StateVariable state;
    for (std::size_t i = 0; i < engine_count; ++i) state.set_bit(i, bit(i));
    return state.hex();
}

TabuMask::TabuMask(std::size_t depth, std::size_t active) : active_(active) {
    require(active <= engine_count, "Active count exceeds 2048");
    set_depth(depth);
}
void TabuMask::set_depth(std::size_t depth) {
    require(depth < engine_count, "Tabu depth must be in 0..2047");
    depth_ = depth;
    counts_.fill(0);
    mask_.reset();
    for (std::size_t i = active_; i < engine_count; ++i) mask_.set(i);
    for (std::size_t age = 0; age < std::min(depth_, size_); ++age) {
        const auto index = history_[(head_ + engine_count - 1 - age) % engine_count];
        ++counts_[index];
        mask_.set(index);
    }
}
void TabuMask::update(bool found, std::size_t winner) {
    if (!found) return;
    require(winner < engine_count, "Winner exceeds 2047");
    if (depth_ && size_ >= depth_) {
        const auto expired = history_[(head_ + engine_count - depth_) % engine_count];
        if (--counts_[expired] == 0 && expired < active_) mask_.reset(expired);
    }
    history_[head_] = static_cast<std::uint16_t>(winner);
    head_ = (head_ + 1) % engine_count;
    size_ = std::min(size_ + 1, engine_count);
    if (depth_) { ++counts_[winner]; mask_.set(winner); }
}

template<std::size_t L> void Tournament::reduce(const SelectorRandom& random) {
    auto& output = std::get<L>(layers_);
    const auto& input = std::get<L - 1>(layers_).valid;
    constexpr std::size_t width = engine_count >> (L + 1);
    constexpr std::size_t random_offset = engine_count - (engine_count >> L);
    for (std::size_t i = 0; i < width; ++i) {
        const bool a = input[2 * i], b = input[2 * i + 1];
        output.valid[i] = a | b;
        output.right[i] = b && (!a || !random.bit(random_offset + i));
    }
    if constexpr (L < 10) reduce<L + 1>(random);
}
template<std::size_t L> void Tournament::descend(std::size_t& index) const {
    index = 2 * index + std::get<L>(layers_).right[index];
    if constexpr (L > 1) descend<L - 1>(index);
}
Selection Tournament::select(const std::bitset<engine_count>& candidates,
                             const SelectorRandom& random) {
    auto& first = std::get<0>(layers_);
    for (std::size_t i = 0; i < 1024; ++i) {
        const bool a = candidates[i], b = candidates[i + 1024];
        first.valid[i] = a | b;
        first.right[i] = b && (!a || !random.bit(i));
    }
    reduce<1>(random); // Ten compile-time-sized layers, each implemented by a for loop.
    if (!std::get<10>(layers_).valid[0]) return {false, 0};
    std::size_t index = 0;
    descend<10>(index);
    return {true, static_cast<std::uint16_t>(index + 1024 * first.right[index])};
}

Problem Problem::load(const std::filesystem::path& directory) {
    Problem p;
    std::map<std::string, std::string> config;
    for (const auto& row : read_rows(directory / "hyperparameters.csv")) {
        require(row.size() == 2, "Hyperparameters must have key,value rows");
        if (row[0] == "key") continue;
        require(config.emplace(row[0], row[1]).second, "Duplicate hyperparameter: " + row[0]);
    }
    auto take = [&](const std::string& key, std::string fallback = "") {
        const auto it = config.find(key);
        if (it == config.end()) { require(!fallback.empty(), "Missing hyperparameter: " + key); return fallback; }
        auto value = it->second;
        config.erase(it);
        return value;
    };
    require(take("format_version") == "1", "Unsupported input format version");
    require(take("engine_size") == "2048", "This model implements exactly 2048 engines");
    const auto convention = take("weight_convention");
    require(convention == "matsubara" || convention == "folded_mif",
            "Expected matsubara or folded_mif weight convention");
    p.folded_mif = convention == "folded_mif";
    auto& h = p.hyper;
    h.active_variable_count = integer(take("active_variable_count"), engine_count);
    h.max_iterations = static_cast<std::uint32_t>(integer(take("max_iterations"), UINT32_MAX));
    h.tabu_depth = integer(take("tabu_depth"), 2047);
    h.random_seed = static_cast<std::uint32_t>(integer(take("random_seed"), UINT32_MAX));
    h.e_off_delta = coefficient(take("e_off_delta"));
    h.init_ising_energy = real(take("init_ising_energy"));
    h.qubo_constant = real(take("qubo_constant"));
    const auto minimum = take("global_min", "unknown");
    h.global_min_known = minimum != "unknown";
    if (h.global_min_known) h.global_min = real(minimum);
    h.batch_seed = integer(take("batch_seed", "2271560481"), UINT64_MAX);
    h.random_start_count = integer(take("random_start_count", "10"), 1000000);
    h.tabu_depth_count = integer(take("tabu_depth_count", "10"), 2048);
    h.tabu_depth_min = integer(take("tabu_depth_min", "5"), 2047);
    h.tabu_depth_max = integer(take("tabu_depth_max", "512"), 2047);
    h.probability_start = real(take("probability_start", "0.05"));
    h.probability_end = real(take("probability_end", "0.9"));
    h.fresh_hardware_seed_per_run = integer(take("fresh_hardware_seed_per_run", "1"), 1) != 0;
    p.starting_state = StateVariable::from_hex(take("starting_state_hex"));
    p.instance_dir = take("instance_dir", "unspecified");
    p.formulation = take("formulation", "unspecified");
    const auto problem_type = take("problem_type", "uav");
    require(problem_type == "uav" || problem_type == "mvc", "Unknown problem_type");
    if (problem_type == "mvc") {
        auto& m = p.mvc;
        m.enabled = true;
        m.penalty = real(take("mvc_penalty"));
        m.edge_count = integer(take("mvc_edge_count"), engine_count*(engine_count-1)/2);
        m.budget_ns = integer(take("mvc_budget_ns"), UINT64_MAX);
        m.budget_source = take("mvc_budget_source");
        m.reference_valid = integer(take("mvc_reference_valid"), 1) != 0;
        m.cover_lower_bound = integer(take("mvc_cover_lower_bound"), engine_count);
        auto optional_integer = [&](const char* key) {
            const auto value = real(take(key));
            require(value >= -1 && value <= INT32_MAX && std::floor(value) == value, "Invalid MVC reference integer");
            return static_cast<int>(value);
        };
        m.reference_optimum = optional_integer("mvc_reference_optimum");
        m.da_cover = optional_integer("mvc_da_cover");
        m.da_time_ms = optional_integer("mvc_da_time_ms");
        m.nov_cover = optional_integer("mvc_nov_cover");
        m.nov_time_ms = optional_integer("mvc_nov_time_ms");
    }
    require(config.empty(), "Unknown hyperparameter: " + (config.empty() ? "" : config.begin()->first));
    const auto n = h.active_variable_count;
    const auto matrix_size = p.folded_mif ? engine_count : n;
    const auto compressed_path = directory / "compressed_weights.csv";
    const auto column_path = directory / "compressed_columns.csv";
    const bool has_compressed = std::filesystem::exists(compressed_path);
    const bool has_columns = std::filesystem::exists(column_path);
    require(has_compressed == has_columns,
            "Compression requires compressed_weights.csv and compressed_columns.csv");
    p.compression_enabled = has_compressed;

    std::string line;
    if (!p.compression_enabled) {
        p.weights.assign(engine_count, std::vector<float>(engine_count, 0));
        // COMPRESSION TEST: Original dense CSV is loaded only when compressed
        // files are absent. Compressed runs never open or parse weights.csv.
        std::ifstream weights(directory / "weights.csv");
        require(bool(weights), "Cannot open weights.csv");
        for (std::size_t i = 0; i < matrix_size; ++i) {
            require(bool(std::getline(weights, line)), "Too few weight rows");
            if (i == 0 && line.substr(0, 3) == "\xEF\xBB\xBF") line.erase(0, 3);
            const auto row = parse_csv_row(line);
            require(row.size() == matrix_size,
                    "Weight row must match the matrix dimension");
            for (std::size_t j = 0; j < matrix_size; ++j)
                p.weights[i][j] = coefficient(row[j]);
        }
        while (std::getline(weights, line))
            require(trim(line).empty(), "Too many weight rows");
    }
    p.init_local_fields = read_vector(
        directory / "init_local_fields.csv", n, !p.folded_mif);
    p.biases = read_vector(
        directory / "biases.csv", n, !p.folded_mif);
    const auto columns = read_rows(directory / "result_columns.csv");
    require(columns.size() == 1, "result_columns.csv must contain one header row");
    p.result_columns = columns[0];

    // COMPRESSION TEST: The earlier mask/rank files are intentionally no longer
    // read. Each packed row is now 256 fixed (column, weight) pairs.
    if (has_compressed) {
        require(!std::filesystem::exists(directory / "weights.csv") ||
                std::filesystem::file_size(directory / "weights.csv") == 0,
                "Compressed input must not include a populated dense weights.csv");
        p.compressed_weights.resize(engine_count);
        std::ifstream compressed_file(compressed_path);
        std::ifstream column_file(column_path);
        require(bool(compressed_file) && bool(column_file),
                "Cannot open compressed matrix files");
        std::string compressed_line, column_line;
        for (std::size_t row = 0; row < engine_count; ++row) {
            require(bool(std::getline(compressed_file, compressed_line)),
                    "Too few compressed weight rows");
            require(bool(std::getline(column_file, column_line)),
                    "Too few compressed column rows");
            const auto value_cells = parse_csv_row(compressed_line);
            const auto column_cells = parse_csv_row(column_line);
            require(value_cells.size() == compressed_weight_count,
                    "Compressed weight row must have 256 columns");
            require(column_cells.size() == compressed_weight_count,
                    "Compressed column row must have 256 entries");

            std::vector<std::uint16_t> source_columns;
            source_columns.reserve(compressed_weight_count);
            for (const auto& cell : column_cells)
                source_columns.push_back(static_cast<std::uint16_t>(
                    integer(cell, UINT16_MAX)));

            std::vector<float> values;
            values.reserve(compressed_weight_count);
            for (const auto& cell : value_cells) values.push_back(coefficient(cell));
            p.compressed_weights[row].configure(source_columns, values);
            for (const float value : values)
                require(std::isfinite(value),
                        "Compressed packed value must be finite");
        }
        while (std::getline(compressed_file, compressed_line))
            require(trim(compressed_line).empty(), "Too many compressed weight rows");
        while (std::getline(column_file, column_line))
            require(trim(column_line).empty(),
                    "Too many compressed column rows");
        if (!p.folded_mif) for (std::size_t row = 0; row < n; ++row)
            for (std::size_t column = 0; column < n; ++column)
                require(p.compressed_weights[row].weight(column) ==
                        p.compressed_weights[column].weight(row),
                        "Compressed matrix must remain symmetric");
    }
    p.validate();
    return p;
}

void Problem::validate() const {
    const auto n = hyper.active_variable_count;
    require(n > 0 && n <= engine_count && hyper.max_iterations > 0, "Need 1..2048 variables and max_iterations >= 1");
    require(hyper.e_off_delta >= 0 && std::isfinite(hyper.e_off_delta), "e_off_delta must be finite and nonnegative");
    require(hyper.tabu_depth < engine_count, "Tabu depth must be in 0..2047");
    require(hyper.probability_start >= 0 && hyper.probability_start <= 1 &&
            hyper.probability_end >= 0 && hyper.probability_end <= 1, "Probabilities must be in [0,1]");
    require(biases.size() == engine_count &&
            init_local_fields.size() == engine_count, "Problem storage must be padded to 2048");
    if (compression_enabled) {
        require(weights.empty(),
                "Compressed mode loaded a dense matrix");
        require(compressed_weights.size() == engine_count,
                "Compressed mode requires 2048 packed rows");
        require(!mvc.enabled,
                "MVC compression mode is not supported by the bitmap test");
        for (std::size_t i = 0; i < engine_count; ++i)
            require(std::isfinite(biases[i]) &&
                    std::isfinite(init_local_fields[i]),
                    "Compressed input contains a nonfinite bias/field");
        return;
    }
    require(weights.size() == engine_count, "Problem storage must be padded to 2048");
    for (std::size_t i = 0; i < engine_count; ++i) {
        require(weights[i].size() == engine_count, "Weight storage must be square");
        require(std::isfinite(biases[i]) && std::isfinite(init_local_fields[i]), "Nonfinite bias/field");
        if (!folded_mif) {
            require(weights[i][i] == 0, "Matsubara weights must have a zero diagonal");
            if (i >= n) require(!starting_state.get_bit(i) && biases[i] == 0 && init_local_fields[i] == 0,
                                "Unused variables must have zero state, bias and field");
        }
        double expected_h = biases[i], magnitude = std::abs(double(biases[i]));
        for (std::size_t j = 0; j < engine_count; ++j) {
            require(std::isfinite(weights[i][j]), "Weights must be finite");
            if (!folded_mif) {
                require(weights[i][j] == weights[j][i],
                        "Matsubara weights must be exactly symmetric after float conversion");
                if (i >= n || j >= n)
                    require(weights[i][j] == 0, "Unused weights must be zero");
            }
            if (j < n && starting_state.get_bit(j)) {
                expected_h += weights[i][j];
                magnitude += std::abs(double(weights[i][j]));
            }
        }
        require(std::abs(expected_h - init_local_fields[i]) <= 1e-5 + 2e-6 * magnitude,
                "Initial field does not match W*x+b at index " + std::to_string(i));
    }
    if (!folded_mif) {
        const double expected_e = energy(starting_state);
        require(std::abs(expected_e - hyper.init_ising_energy) <=
                1e-5 + 2e-6 * std::max(std::abs(expected_e), std::abs(hyper.init_ising_energy)),
                "init_ising_energy does not match starting state and weights/biases");
    }
    if (mvc.enabled) {
        require(mvc.penalty > 1 && std::isfinite(mvc.penalty), "MVC penalty must exceed 1");
        std::size_t edges_twice = 0;
        for (std::size_t i=0; i<n; ++i) {
            std::size_t degree = 0;
            for (std::size_t j=0; j<n; ++j) {
                require(weights[i][j] == 0 || weights[i][j] == -static_cast<float>(mvc.penalty),
                        "MVC weights must be zero or -P");
                degree += weights[i][j] != 0;
            }
            edges_twice += degree;
            require(biases[i] == static_cast<float>(mvc.penalty*degree-1), "MVC bias must be P*degree-1");
        }
        require(edges_twice == 2*mvc.edge_count && hyper.qubo_constant == mvc.penalty*mvc.edge_count,
                "MVC edge count/constant mismatch");
        require(mvc.cover_lower_bound <= n, "MVC lower bound exceeds node count");
        require(!mvc.reference_valid || (mvc.reference_optimum >= static_cast<int>(mvc.cover_lower_bound)
                && mvc.reference_optimum <= static_cast<int>(n)), "Invalid MVC reference target");
    }
}
std::vector<float> Problem::local_fields(const StateVariable& state) const {
    // COMPRESSION TEST: Any local-field caller, not only Solver::step, is
    // routed to the packed representation during a compressed run.
    if (compression_enabled) return compressed_local_fields(state);
    std::vector<float> h = biases;
    for (std::size_t i = 0; i < hyper.active_variable_count; ++i) {
        double value = biases[i];
        for (std::size_t j = 0; j < hyper.active_variable_count; ++j)
            if (state.get_bit(j)) value += weights[i][j];
        h[i] = static_cast<float>(value);
        require(std::isfinite(h[i]), "Initial local field exceeds float range");
    }
    return h;
}
std::vector<float> Problem::compressed_local_fields(
    const StateVariable& state) const {
    std::vector<float> h = biases;
    for (std::size_t i = 0; i < hyper.active_variable_count; ++i) {
        double value = biases[i];
        for (std::size_t j = 0; j < hyper.active_variable_count; ++j)
            if (state.get_bit(j))
                value += compressed_weights[i].weight(j);
        h[i] = static_cast<float>(value);
        require(std::isfinite(h[i]),
                "Compressed initial local field exceeds float range");
    }
    return h;
}
double Problem::energy(const StateVariable& state) const {
    // COMPRESSION TEST: Result recomputation also uses only the packed matrix
    // during a compressed run.
    if (compression_enabled) return compressed_energy(state);
    double energy = 0;
    for (std::size_t i = 0; i < hyper.active_variable_count; ++i) if (state.get_bit(i)) {
        energy -= biases[i];
        for (std::size_t j = 0; j < i; ++j)
            if (state.get_bit(j)) energy -= weights[i][j];
    }
    return energy;
}
double Problem::compressed_energy(const StateVariable& state) const {
    double energy = 0;
    for (std::size_t i = 0; i < hyper.active_variable_count; ++i)
        if (state.get_bit(i)) {
            energy -= biases[i];
            for (std::size_t j = 0; j < i; ++j)
                if (state.get_bit(j))
                    energy -= compressed_weights[i].weight(j);
        }
    return energy;
}
float Problem::simulated_weight(std::size_t row, std::size_t column) const {
    if (row >= hyper.active_variable_count ||
        column >= hyper.active_variable_count) return 0;
    if (compression_enabled) {
        // COMPRESSION TEST: This is the bitmap-ranked hashmap path. A missing
        // bit returns zero; a set bit maps to packed_values[rank].
        return compressed_weights[row].weight(column);
    }
    return weights[row][column];
}

Solver::Solver(const Problem& p, const StateVariable& start, std::size_t depth,
               std::uint32_t seed, bool use_exported)
    : problem_(p), state_(start), best_state_(start), random_(seed),
      tabu_(depth, p.hyper.active_variable_count) {
    if (use_exported) require(start.bits() == p.starting_state.bits(), "Exported fields require exported starting state");
    if (!p.folded_mif)
        for (std::size_t i = p.hyper.active_variable_count; i < engine_count; ++i)
            require(!start.get_bit(i), "Starting state sets unused variables");
    // COMPRESSION TEST: Exported dense fields are retained for the baseline.
    // const auto fields = use_exported ? p.init_local_fields : p.local_fields(start);
    const auto fields = p.compression_enabled
        ? p.compressed_local_fields(start)
        : (use_exported ? p.init_local_fields : p.local_fields(start));
    for (std::size_t i = 0; i < engine_count; ++i) engines_[i].load(fields[i]);
    // COMPRESSION TEST: Use compressed energy only for the compressed run.
    // energy_ = use_exported ? p.hyper.init_ising_energy : p.energy(start);
    energy_ = p.compression_enabled
        ? p.compressed_energy(start)
        : (use_exported ? p.hyper.init_ising_energy : p.energy(start));
    best_energy_ = energy_;
}
Iteration Solver::step() {
    // S_SIEVE_WAIT snapshots every ADB before any engine/state update.
    std::bitset<engine_count> candidates;
    for (std::size_t i = 0; i < engine_count; ++i)
        candidates[i] = engines_[i].delta_energy(state_.get_bit(i)) <= e_off_;
    candidates &= ~tabu_.bits();
    // S_SIEVE_WAIT2 advances once even if every candidate is rejected.
    // S_SIEVE_WAIT3 lets the matrix's layer-5 register settle to this same
    // random word before S_UPDATE, so the complete tree uses advanced RNG.
    random_.advance();
    const auto winner = tournament_.select(candidates, random_);
    Iteration result;
    result.number = ++iteration_;
    result.e_off_before = e_off_;
    if (winner.valid) {
        result.flipped_bit = winner.index;
        result.delta_e = engines_[winner.index].delta_energy(state_.get_bit(winner.index));
        energy_ += result.delta_e; // Old X_i and old h_i, as at S_UPDATE.
        state_.toggle_bit(winner.index);
        tabu_.update(true, winner.index);
        e_off_ *= 0.5f;
        // S_DEGLORIA uses the NEW winner bit and the OLD latched winner index.
        // COMPRESSION TEST: Original dense row broadcast is kept for reference.
        // const auto& selected_weights = problem_.weights[winner.index];
        // const bool committed = state_.get_bit(winner.index);
        // for (std::size_t i = 0; i < engine_count; ++i)
        //     engines_[i].update(selected_weights[i], committed);
        const bool committed = state_.get_bit(winner.index);
        for (std::size_t i = 0; i < engine_count; ++i)
            // COMPRESSION TEST: Engine i owns row i and performs a mask/rank
            // lookup for winner index j; an absent bit returns weight zero.
            engines_[i].update(
                problem_.simulated_weight(i, winner.index), committed);
    } else e_off_ += problem_.hyper.e_off_delta;
    require(std::isfinite(e_off_) && std::isfinite(energy_), "Nonfinite runtime energy/offset");
    if (energy_ < best_energy_) {
        best_energy_ = energy_;
        best_state_ = state_;
        best_iteration_ = iteration_;
    }
    result.e_off = e_off_;
    result.ising_energy = energy_;
    return result;
}

std::vector<Run> make_plan(const Problem& p) {
    const auto& h = p.hyper;
    const auto hard_max = std::min<std::size_t>(2047, h.active_variable_count > 5 ? h.active_variable_count - 5 : 0);
    const auto maximum = std::min(h.tabu_depth_max, hard_max);
    require(h.tabu_depth_min >= (p.mvc.enabled ? 1u : 5u) && maximum >= h.tabu_depth_min && h.tabu_depth_count > 0,
            "Empty batch tabu range; use --single/--plan for small problems");
    require(h.tabu_depth_count <= maximum - h.tabu_depth_min + 1, "Not enough distinct batch tabu depths");
    require(h.random_start_count > 0, "random_start_count must be positive for a batch");
    std::mt19937_64 rng(h.batch_seed);
    // Explicit distributions make native plan replay portable across C++ libraries.
    auto bounded = [&](std::uint64_t bound) {
        const auto threshold = (std::uint64_t(0) - bound) % bound;
        std::uint64_t value;
        do { value = rng(); } while (value < threshold);
        return value % bound;
    };
    auto unit = [&]() { return static_cast<double>(rng() >> 11) * 0x1.0p-53; };
    std::vector<std::size_t> pool(maximum - h.tabu_depth_min + 1);
    std::iota(pool.begin(), pool.end(), h.tabu_depth_min);
    for (std::size_t i = 0; i < h.tabu_depth_count; ++i)
        std::swap(pool[i], pool[i + bounded(pool.size() - i)]);
    pool.resize(h.tabu_depth_count);
    std::sort(pool.begin(), pool.end());
    std::vector<Run> plan;
    std::set<std::uint32_t> used_seeds;
    for (std::size_t d = 0; d < pool.size(); ++d) {
        std::set<std::string> used_states;
        StateVariable ones;
        for (std::size_t i = 0; i < h.active_variable_count; ++i) ones.set_bit(i);
        used_states.insert(ones.hex());
        for (std::size_t s = 0; s <= h.random_start_count; ++s) {
            Run run;
            run.number = plan.size() + 1; run.depth_index = d + 1; run.start_index = s + 1;
            run.depth = pool[d]; run.hardware_seed = h.random_seed;
            run.probability = s == h.random_start_count ? 1 : h.probability_start +
                (h.probability_end - h.probability_start) * double(s) / double(std::max<std::size_t>(1, h.random_start_count - 1));
            run.kind = s == h.random_start_count ? "all_ones" : "random";
            if (p.mvc.enabled && d > 0) run.start = plan[s].start;
            else if (run.kind == "all_ones") run.start = ones;
            else {
                std::size_t attempts = 0;
                do {
                    require(++attempts <= 10000, "Cannot generate distinct starts; adjust probabilities/start count");
                    for (std::size_t i = 0; i < h.active_variable_count; ++i)
                        run.start.set_bit(i, unit() < run.probability);
                } while (!used_states.insert(run.start.hex()).second);
            }
            if (h.fresh_hardware_seed_per_run) do {
                run.hardware_seed = static_cast<std::uint32_t>(bounded(UINT32_MAX) + 1);
            } while (!used_seeds.insert(run.hardware_seed).second);
            plan.push_back(run);
        }
    }
    return plan;
}
std::vector<Run> load_plan(const std::filesystem::path& path, const Problem& p) {
    const auto rows = read_rows(path);
    require(rows.size() > 1, "Run plan is empty");
    const auto& columns = rows[0];
    std::vector<Run> plan;
    for (std::size_t i = 1; i < rows.size(); ++i) {
        require(rows[i].size() == columns.size(), "Ragged run plan");
        auto cell = [&](const std::string& key) -> const std::string& {
            auto it = std::find(columns.begin(), columns.end(), key);
            require(it != columns.end(), "Run plan missing " + key);
            return rows[i][static_cast<std::size_t>(it - columns.begin())];
        };
        Run r;
        r.number = integer(cell("run"), UINT32_MAX);
        require(r.number == i, "Run numbers must be sequential from 1");
        r.depth_index = integer(cell("tabu_depth_index"), UINT32_MAX);
        r.start_index = integer(cell("start_index"), UINT32_MAX);
        r.depth = integer(cell("tabu_depth"), 2047);
        r.hardware_seed = static_cast<std::uint32_t>(integer(cell("hardware_random_seed"), UINT32_MAX));
        r.kind = cell("kind"); r.probability = real(cell("one_probability"));
        require(r.probability >= 0 && r.probability <= 1, "Run plan probability outside [0,1]");
        r.start = StateVariable::from_hex(cell("starting_state_hex"));
        for (std::size_t bit = p.hyper.active_variable_count; bit < engine_count; ++bit)
            require(!r.start.get_bit(bit), "Run plan sets unused variables");
        plan.push_back(r);
    }
    return plan;
}
void save_plan(const std::filesystem::path& path, const std::vector<Run>& plan) {
    std::ofstream out(path);
    require(bool(out), "Cannot write run plan");
    write_csv_row(out, {"run", "tabu_depth_index", "start_index", "tabu_depth", "hardware_random_seed",
                        "kind", "one_probability", "starting_state_hex"});
    for (const auto& r : plan) {
        std::ostringstream probability;
        probability << std::setprecision(17) << r.probability;
        write_csv_row(out, {std::to_string(r.number), std::to_string(r.depth_index),
            std::to_string(r.start_index), std::to_string(r.depth), std::to_string(r.hardware_seed), r.kind,
            probability.str(), r.start.hex()});
    }
    require(bool(out), "Failed to write run plan");
}
} // namespace bitsieve
