import csv
import json
import math
from pathlib import Path
from typing import Dict, List, Tuple

import matplotlib.pyplot as plt


ACTIVE_VARIABLE_COUNT = 1990
ITERATIONS = 500
CAPACITIES = (242, 240, 192, 128)


def load_dense_model() -> Tuple[List[List[Tuple[int, float]]],
                                 List[List[Tuple[int, float]]],
                                 List[float]]:
    root = Path(__file__).resolve().parent
    lower_by_row: List[List[Tuple[int, float]]] = [
        [] for _ in range(ACTIVE_VARIABLE_COUNT)
    ]
    incident_by_column: List[List[Tuple[int, float]]] = [
        [] for _ in range(ACTIVE_VARIABLE_COUNT)
    ]
    with (root / "mif_input_dense" / "weights.csv").open(
        newline="", encoding="ascii"
    ) as stream:
        for row, cells in enumerate(csv.reader(stream)):
            if row >= ACTIVE_VARIABLE_COUNT:
                break
            for column, raw_value in enumerate(cells[:row]):
                value = float(raw_value)
                if value:
                    lower_by_row[row].append((column, value))
                    incident_by_column[column].append((row, value))

    with (root / "mif_input_dense" / "biases.csv").open(
        newline="", encoding="ascii"
    ) as stream:
        biases = [float(value) for value in next(csv.reader(stream))]
    return lower_by_row, incident_by_column, biases


def dense_energy(
    state: int,
    lower_by_row: List[List[Tuple[int, float]]],
    biases: List[float],
) -> float:
    energy = 0.0
    for row in range(ACTIVE_VARIABLE_COUNT):
        if (state >> row) & 1:
            energy -= biases[row]
            energy -= sum(
                weight
                for column, weight in lower_by_row[row]
                if (state >> column) & 1
            )
    return energy


def dense_flip_delta(
    state: int,
    bit: int,
    lower_by_row: List[List[Tuple[int, float]]],
    incident_by_column: List[List[Tuple[int, float]]],
    biases: List[float],
) -> float:
    contribution = biases[bit]
    contribution += sum(
        weight for column, weight in lower_by_row[bit]
        if (state >> column) & 1
    )
    contribution += sum(
        weight for row, weight in incident_by_column[bit]
        if (state >> row) & 1
    )
    return -contribution if not ((state >> bit) & 1) else contribution


def load_start_states(result_directory: Path) -> Dict[int, int]:
    starts = {}
    with (result_directory / "run_plan.csv").open(
        newline="", encoding="ascii"
    ) as stream:
        for row in csv.DictReader(stream):
            run = int(row["run"])
            starts[run] = int(row["starting_state_hex"], 16)
    return starts


def process_trace(
    result_directory: Path,
    lower_by_row: List[List[Tuple[int, float]]],
    incident_by_column: List[List[Tuple[int, float]]],
    biases: List[float],
) -> Tuple[List[float], List[float], Dict[str, float]]:
    starts = load_start_states(result_directory)
    per_run_best = {
        run: [dense_energy(state, lower_by_row, biases)]
        for run, state in starts.items()
    }
    current_states = dict(starts)
    current_energies = {
        run: values[0] for run, values in per_run_best.items()
    }
    seen_iterations = {run: 0 for run in starts}
    invalid_states = 0

    with (result_directory / "trace.csv").open(
        newline="", encoding="ascii"
    ) as stream:
        for row in csv.DictReader(stream):
            run = int(row["run"])
            iteration = int(row["iteration"])
            if run not in starts:
                raise RuntimeError(f"Trace references unknown run {run}")
            if iteration != seen_iterations[run] + 1:
                raise RuntimeError(
                    f"Run {run} skipped from iteration "
                    f"{seen_iterations[run]} to {iteration}"
                )
            if iteration > ITERATIONS:
                raise RuntimeError(f"Trace exceeds {ITERATIONS} iterations")

            new_state = int(row["current_state_hex"], 16)
            if new_state < 0 or new_state >= (1 << 2048):
                invalid_states += 1
                raise RuntimeError(f"Run {run}, iteration {iteration} is not 2048-bit")
            old_state = current_states[run]
            changed = new_state ^ old_state
            if changed and changed & (changed - 1):
                invalid_states += 1
                raise RuntimeError(
                    f"Run {run}, iteration {iteration} flipped multiple bits"
                )

            energy = current_energies[run]
            if changed:
                bit = changed.bit_length() - 1
                if bit >= ACTIVE_VARIABLE_COUNT:
                    invalid_states += 1
                    raise RuntimeError(
                        f"Run {run}, iteration {iteration} flipped inactive bit {bit}"
                    )
                energy += dense_flip_delta(
                    old_state, bit, lower_by_row,
                    incident_by_column, biases
                )
            if not math.isfinite(energy):
                invalid_states += 1
                raise RuntimeError(
                    f"Run {run}, iteration {iteration} has nonfinite dense energy"
                )

            current_states[run] = new_state
            current_energies[run] = energy
            previous_best = per_run_best[run][-1]
            per_run_best[run].append(min(previous_best, energy))
            seen_iterations[run] = iteration

    expected_runs = len(starts)
    if expected_runs == 0:
        raise RuntimeError(f"No runs in {result_directory}")
    if any(count != ITERATIONS for count in seen_iterations.values()):
        raise RuntimeError(f"Trace in {result_directory} is incomplete")

    global_best = [
        min(per_run_best[run][epoch] for run in starts)
        for epoch in range(ITERATIONS + 1)
    ]
    mean_best = [
        sum(per_run_best[run][epoch] for run in starts) / expected_runs
        for epoch in range(ITERATIONS + 1)
    ]
    with (result_directory / "best_run_result.json").open(
        encoding="ascii"
    ) as stream:
        best_result = json.load(stream)
    return global_best, mean_best, {
        "runs": float(expected_runs),
        "valid_states": float(expected_runs * ITERATIONS),
        "invalid_states": float(invalid_states),
        "final_global_best": global_best[-1],
        "final_mean_best": mean_best[-1],
        "runtime_best": float(best_result["ising_energy"]),
        "best_run": float(best_result["run"]),
        "best_trial": float(best_result["trial"]),
    }


def main() -> None:
    root = Path(__file__).resolve().parent
    lower_by_row, incident_by_column, biases = load_dense_model()
    curves: Dict[int, Tuple[List[float], List[float], Dict[str, float]]] = {}
    for capacity in CAPACITIES:
        directory = root / f"results_energy_curve_cap{capacity}_500"
        curves[capacity] = process_trace(
            directory, lower_by_row, incident_by_column, biases
        )

    with (root / "compression_energy_500.csv").open(
        "w", newline="", encoding="ascii"
    ) as stream:
        fieldnames = ["iteration"]
        for capacity in CAPACITIES:
            fieldnames.extend(
                [f"cap{capacity}_global_best", f"cap{capacity}_mean_best"]
            )
        writer = csv.DictWriter(stream, fieldnames=fieldnames)
        writer.writeheader()
        for iteration in range(ITERATIONS + 1):
            row = {"iteration": iteration}
            for capacity in CAPACITIES:
                global_best, mean_best, _ = curves[capacity]
                row[f"cap{capacity}_global_best"] = global_best[iteration]
                row[f"cap{capacity}_mean_best"] = mean_best[iteration]
            writer.writerow(row)

    fig, axes = plt.subplots(2, 1, figsize=(12, 9), sharex=True)
    for capacity in CAPACITIES:
        global_best, mean_best, _ = curves[capacity]
        axes[0].plot(global_best, label=f"cap {capacity}")
        axes[1].plot(mean_best, label=f"cap {capacity}")
    axes[0].set_title("500-iteration energy curves on the original dense objective")
    axes[0].set_ylabel("Best energy across 110 runs")
    axes[1].set_ylabel("Mean per-run best energy")
    axes[1].set_xlabel("Iteration / epoch")
    axes[0].grid(True, alpha=0.3)
    axes[1].grid(True, alpha=0.3)
    axes[0].legend()
    axes[1].legend()
    fig.tight_layout()
    figure_path = root / "compression_energy_500.png"
    fig.savefig(figure_path, dpi=180)
    plt.close(fig)

    summary_path = root / "compression_energy_500_summary.csv"
    with summary_path.open("w", newline="", encoding="ascii") as stream:
        writer = csv.writer(stream)
        writer.writerow(
            [
                "capacity",
                "runs",
                "iterations_per_run",
                "valid_states_checked",
                "invalid_states",
                "runtime_best",
                "dense_global_best",
                "dense_mean_best",
                "best_run",
                "best_trial",
            ]
        )
        for capacity in CAPACITIES:
            _, _, summary = curves[capacity]
            writer.writerow(
                [
                    capacity,
                    int(summary["runs"]),
                    ITERATIONS,
                    int(summary["valid_states"]),
                    int(summary["invalid_states"]),
                    summary["runtime_best"],
                    summary["final_global_best"],
                    summary["final_mean_best"],
                    int(summary["best_run"]),
                    int(summary["best_trial"]),
                ]
            )
    print(f"Created {figure_path}")
    print(f"Created {summary_path}")
    print(f"Created {root / 'compression_energy_500.csv'}")


if __name__ == "__main__":
    main()
