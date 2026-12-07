from pathlib import Path


N = 1024
output = Path(__file__).parent / "test_input"
output.mkdir(exist_ok=True)

row = ",".join(["0"] * N)
with (output / "weights.csv").open("w", newline="") as file:
    for _ in range(N):
        file.write(row + "\n")

biases = ",".join(["0"] * N)
(output / "biases.csv").write_text(biases + "\n")
(output / "init_local_fields.csv").write_text(biases + "\n")

hyperparameters = """key,value
format_version,1
engine_size,2048
weight_convention,matsubara
active_variable_count,1024
max_iterations,100
tabu_depth,5
random_seed,123456789
e_off_delta,0.25
init_ising_energy,0
qubo_constant,0
global_min,0
batch_seed,987654321
random_start_count,10
tabu_depth_count,1
tabu_depth_min,5
tabu_depth_max,5
probability_start,0.05
probability_end,0.9
fresh_hardware_seed_per_run,1
starting_state_hex,0
instance_dir,test_input
formulation,zero_matrix_test
problem_type,uav
"""
(output / "hyperparameters.csv").write_text(hyperparameters)

result_columns = (
    "run,tabu_depth_index,start_index,tabu_depth,kind,one_probability,"
    "starting_active_one_count,instance_dir,active_variable_count,engine_size,"
    "formulation,max_iterations,batch_seed,hardware_random_seed,"
    "hardware_random_seed_hex,starting_state_hex,global_min_known,best_trial,"
    "best_state_hex,ising_energy,hovering_energy,status\n"
)
(output / "result_columns.csv").write_text(result_columns)

print(f"Created {N}x{N} test CSV set in {output}")
