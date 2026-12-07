import csv
from pathlib import Path
from typing import List


ACTIVE_VARIABLE_COUNT = 1990


def dense_energy_evaluator() -> object:
    root = Path(__file__).resolve().parent
    lower_triangle: List[List[tuple[int, float]]] = []
    with (root / "mif_input_dense" / "weights.csv").open(
        newline="", encoding="ascii"
    ) as stream:
        for row, cells in enumerate(csv.reader(stream)):
            sparse = []
            for column, raw_value in enumerate(cells[:row]):
                value = float(raw_value)
                if value:
                    sparse.append((column, value))
            lower_triangle.append(sparse)

    with (root / "mif_input_dense" / "biases.csv").open(
        newline="", encoding="ascii"
    ) as stream:
        biases = [float(value) for value in next(csv.reader(stream))]

    def evaluate(state_hex: str) -> float:
        state = int(state_hex, 16)
        energy = 0.0
        for row in range(ACTIVE_VARIABLE_COUNT):
            if (state >> row) & 1:
                energy -= biases[row]
                energy -= sum(
                    weight
                    for column, weight in lower_triangle[row]
                    if (state >> column) & 1
                )
        return energy

    return evaluate


def main() -> None:
    root = Path(__file__).resolve().parent
    result_directories = {
        "cap242": "results_lossless_cap242_100",
        "cap240": "results_lossy_cap240_100",
        "cap192": "results_lossy_cap192_100",
        "cap128": "results_lossy_cap128_100",
    }
    evaluate = dense_energy_evaluator()
    dense_results: dict[str, List[float]] = {}
    baseline_rows = None

    for label, directory in result_directories.items():
        path = root / directory / "batch_results.csv"
        rows = list(csv.DictReader(path.open(newline="", encoding="ascii")))
        if baseline_rows is None:
            baseline_rows = rows
        energies = [evaluate(row["best_state_hex"]) for row in rows]
        dense_results[label] = energies
        best_index = min(range(len(energies)), key=energies.__getitem__)
        runtime_best = min(float(row["ising_energy"]) for row in rows)
        print(
            f"{label}: dense_min={energies[best_index]} "
            f"run={rows[best_index]['run']} "
            f"trial={rows[best_index]['best_trial']} "
            f"dense_avg={sum(energies) / len(energies):.6f} "
            f"runtime_best={runtime_best}"
        )

    baseline = dense_results["cap242"]
    for label in ("cap240", "cap192", "cap128"):
        differences = [
            candidate - reference
            for candidate, reference in zip(dense_results[label], baseline)
        ]
        print(
            f"{label}_dense_delta: "
            f"better={sum(delta < 0 for delta in differences)} "
            f"worse={sum(delta > 0 for delta in differences)} "
            f"equal={sum(delta == 0 for delta in differences)} "
            f"avg={sum(differences) / len(differences):.6f} "
            f"max_abs={max(abs(delta) for delta in differences)}"
        )


if __name__ == "__main__":
    main()
