#pragma once

#include <array>
#include <bitset>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <limits>
#include <string>
#include <tuple>
#include <vector>

namespace bitsieve {

constexpr std::size_t engine_count = 2048;
// COMPRESSION TEST: One row remains owned by each of the 2048 engines. Each
// row has 256 fixed (original column, weight) entries for direct comparison.
constexpr std::size_t compressed_weight_count = 256;
constexpr std::uint16_t invalid_compressed_column = UINT16_MAX;
// COMPRESSION TEST: The bitmap/popcount constants are retained as a disabled
// reference for the earlier experiment.
// constexpr std::size_t mask_word_bits = 32;
// constexpr std::size_t mask_word_count =
//     (engine_count + mask_word_bits - 1) / mask_word_bits;

class CompressedRow {
public:
    void configure(const std::vector<std::uint16_t>& columns,
                   const std::vector<float>& values);
    float weight(std::size_t column) const;
    std::size_t retained_count() const { return retained_count_; }

private:
    // COMPRESSION TEST: Compare the winner index against 256 stored column
    // tags. This models one fixed parallel comparator bank per engine.
    std::array<std::uint16_t, compressed_weight_count> columns_{};
    std::array<float, compressed_weight_count> values_{};
    std::size_t retained_count_ = 0;
};

struct LFSR16 {
    std::uint16_t state = 1;

    explicit LFSR16(std::uint16_t seed = 1) : state(seed == 0 ? 1 : seed) {}

    bool bit(std::size_t index) const {
        return (state >> index) & 1u;
    }

    void next() {
        const bool feedback =
            ((state >> 15) ^ (state >> 13) ^ (state >> 12) ^ (state >> 10)) & 1u;
        state = static_cast<std::uint16_t>(
            (state << 1) | static_cast<std::uint16_t>(feedback));
    }
};

class StateVariable {
public:
    StateVariable() = default;
    explicit StateVariable(const std::bitset<engine_count>& bits) : bits_(bits) {}

    bool get_bit(std::size_t index) const { return bits_[index]; }
    void set_bit(std::size_t index, bool value = true) { bits_.set(index, value); }
    void toggle_bit(std::size_t index) { bits_.flip(index); }
    std::size_t count_ones() const { return bits_.count(); }
    const std::bitset<engine_count>& bits() const { return bits_; }

    std::string hex() const;
    static StateVariable from_hex(std::string text);

private:
    std::bitset<engine_count> bits_;
};

inline std::uint16_t selector_lane_seed(std::uint32_t master_seed, std::uint32_t lane) {
    std::uint32_t mixed = master_seed ^ (0x9E3779B9u + lane * 0x7F4A7C15u);
    mixed ^= mixed >> 16;
    mixed ^= mixed << 7;
    mixed ^= mixed >> 9;
    const std::uint16_t folded =
        static_cast<std::uint16_t>(mixed) ^
        static_cast<std::uint16_t>(mixed >> 16);
    return folded == 0 ? 1 : folded;
}

class SelectorRandom {
public:
    explicit SelectorRandom(std::uint32_t seed = 1) { reset(seed); }

    void reset(std::uint32_t seed);
    void advance();
    bool bit(std::size_t index) const {
        return lanes_[index / 16].bit(index % 16);
    }
    std::uint16_t lane(std::size_t index) const { return lanes_[index].state; }
    std::string hex() const;

private:
    std::array<LFSR16, 128> lanes_{};
};

class TabuMask {
public:
    TabuMask(std::size_t depth, std::size_t active);

    void set_depth(std::size_t depth);
    void update(bool found, std::size_t winner);
    const std::bitset<engine_count>& bits() const { return mask_; }

private:
    std::size_t active_ = 0;
    std::size_t depth_ = 0;
    std::size_t head_ = 0;
    std::size_t size_ = 0;
    std::array<std::uint16_t, engine_count> history_{};
    std::array<std::uint16_t, engine_count> counts_{};
    std::bitset<engine_count> mask_;
};

struct Selection {
    bool valid = false;
    std::uint16_t index = 0;
};

template<std::size_t Width>
struct TournamentLayer {
    std::array<bool, Width> valid{};
    std::array<bool, Width> right{};
};

class Tournament {
public:
    Selection select(const std::bitset<engine_count>& candidates,
                     const SelectorRandom& random);

private:
    std::tuple<TournamentLayer<1024>, TournamentLayer<512>,
               TournamentLayer<256>, TournamentLayer<128>,
               TournamentLayer<64>, TournamentLayer<32>,
               TournamentLayer<16>, TournamentLayer<8>,
               TournamentLayer<4>, TournamentLayer<2>,
               TournamentLayer<1>> layers_;

    template<std::size_t Layer>
    void reduce(const SelectorRandom& random);
    template<std::size_t Layer>
    void descend(std::size_t& index) const;
};

class Engine {
public:
    void load(float local_field) { local_field_ = local_field; }

    float delta_energy(bool state_bit) const {
        return state_bit ? local_field_ : -local_field_;
    }

    void update(float weight, bool committed_state) {
        local_field_ += committed_state ? weight : -weight;
    }

private:
    float local_field_ = 0;
};

struct Hyperparameters {
    std::size_t active_variable_count = 0;
    std::uint32_t max_iterations = 0;
    std::size_t tabu_depth = 0;
    std::uint32_t random_seed = 0;
    float e_off_delta = 0;
    double init_ising_energy = 0;
    double qubo_constant = 0;
    bool global_min_known = false;
    double global_min = 0;
    std::uint64_t batch_seed = 0;
    std::size_t random_start_count = 0;
    std::size_t tabu_depth_count = 0;
    std::size_t tabu_depth_min = 0;
    std::size_t tabu_depth_max = 0;
    double probability_start = 0;
    double probability_end = 0;
    bool fresh_hardware_seed_per_run = true;
};

struct MvcParameters {
    bool enabled = false;
    double penalty = 0;
    std::size_t edge_count = 0;
    std::uint64_t budget_ns = 0;
    std::string budget_source;
    bool reference_valid = false;
    std::size_t cover_lower_bound = 0;
    int reference_optimum = -1;
    int da_cover = -1;
    int da_time_ms = -1;
    int nov_cover = -1;
    int nov_time_ms = -1;
};

struct Problem {
    Hyperparameters hyper;
    MvcParameters mvc;
    StateVariable starting_state;
    std::string instance_dir;
    std::string formulation;
    std::vector<std::vector<float>> weights;
    // COMPRESSION TEST: Bitmap-compressed row storage is the only matrix
    // representation loaded and read when compression_enabled is true.
    bool compression_enabled = false;
    std::vector<CompressedRow> compressed_weights;
    std::vector<float> init_local_fields;
    std::vector<float> biases;
    std::vector<std::string> result_columns;
    // COMPRESSION TEST: MIF data preserves the FPGA's folded 10-bit addressing
    // and may be directional, unlike the original symmetric Matsubara CSVs.
    bool folded_mif = false;

    static Problem load(const std::filesystem::path& directory);
    void validate() const;
    std::vector<float> local_fields(const StateVariable& state) const;
    std::vector<float> compressed_local_fields(const StateVariable& state) const;
    double energy(const StateVariable& state) const;
    double compressed_energy(const StateVariable& state) const;
    float simulated_weight(std::size_t row, std::size_t column) const;
};

struct Iteration {
    std::uint64_t number = 0;
    std::uint16_t flipped_bit = 0;
    float delta_e = 0;
    float e_off_before = 0;
    float e_off = 0;
    double ising_energy = 0;
};

struct Run {
    std::size_t number = 0;
    std::size_t depth_index = 0;
    std::size_t start_index = 0;
    std::size_t depth = 0;
    std::uint32_t hardware_seed = 0;
    std::string kind;
    double probability = 0;
    StateVariable start;
};

class Solver {
public:
    Solver(const Problem& problem, const StateVariable& start, std::size_t depth,
           std::uint32_t seed, bool use_exported = false);

    Iteration step();
    const StateVariable& state() const { return state_; }
    const StateVariable& best_state() const { return best_state_; }
    double best_energy() const { return best_energy_; }
    std::uint64_t best_iteration() const { return best_iteration_; }
    const SelectorRandom& random() const { return random_; }
    const TabuMask& tabu() const { return tabu_; }

private:
    const Problem& problem_;
    StateVariable state_;
    StateVariable best_state_;
    SelectorRandom random_;
    TabuMask tabu_;
    Tournament tournament_;
    std::array<Engine, engine_count> engines_{};
    std::uint64_t iteration_ = 0;
    float e_off_ = 0;
    double energy_ = 0;
    double best_energy_ = 0;
    std::uint64_t best_iteration_ = 0;
};

std::vector<std::string> parse_csv_row(const std::string& line);
void write_csv_row(std::ostream& out, const std::vector<std::string>& fields);
std::vector<Run> make_plan(const Problem& problem);
std::vector<Run> load_plan(const std::filesystem::path& path, const Problem& problem);
void save_plan(const std::filesystem::path& path, const std::vector<Run>& plan);

} // namespace bitsieve
