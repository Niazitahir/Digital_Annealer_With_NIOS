import argparse
import csv
import re
import shutil
from pathlib import Path
from typing import Dict, List, Tuple


ENGINE_COUNT = 2048
BANK_COUNT = 1024
ROW_CAPACITY = 256
MASK_WORD_BITS = 32
INVALID_COLUMN = 65535

Matrix = List[List[int]]


def read_mif(path: Path) -> Tuple[int, int, Dict[int, int]]:
    text = path.read_text(encoding="ascii", errors="strict")
    width_match = re.search(r"WIDTH\s*=\s*(\d+)", text, re.IGNORECASE)
    depth_match = re.search(r"DEPTH\s*=\s*(\d+)", text, re.IGNORECASE)
    content_match = re.search(
        r"CONTENT\s+BEGIN(.*?)END\s*;", text, re.IGNORECASE | re.DOTALL
    )
    if not width_match or not depth_match or not content_match:
        raise ValueError(f"Invalid MIF: {path}")

    width = int(width_match.group(1))
    depth = int(depth_match.group(1))
    values: Dict[int, int] = {}
    for statement in content_match.group(1).split(";"):
        if ":" not in statement:
            continue
        address, raw_value = statement.split(":", 1)
        address = address.strip()
        value = int(raw_value.strip(), 16)
        if address.startswith("[") and address.endswith("]"):
            first, last = address[1:-1].split("..")
            for current in range(int(first, 16), int(last, 16) + 1):
                values[current] = value
        else:
            values[int(address, 16)] = value
    return width, depth, values


def signed(value: int, width: int) -> int:
    sign_bit = 1 << (width - 1)
    return value - (1 << width) if value & sign_bit else value


def read_hardware_matrix(bank_directory: Path) -> Matrix:
    folded_rows: List[List[int]] = []
    for bank in range(BANK_COUNT):
        path = bank_directory / f"sym_matrix_bank_{bank:04d}.mif"
        width, depth, values = read_mif(path)
        if width != 10 or depth != ENGINE_COUNT:
            raise ValueError(f"Unexpected QUBO bank dimensions in {path}")
        folded_rows.append(
            [signed(values.get(column, 0) & 0x3FF, 10) for column in range(BANK_COUNT)]
        )
    for bank in range(BANK_COUNT):
        path = bank_directory / f"sym_matrix_bank_{bank:04d}.mif"
        _, _, values = read_mif(path)
        folded_rows.append(
            [
                signed(values.get(BANK_COUNT + column, 0) & 0x3FF, 10)
                for column in range(BANK_COUNT)
            ]
        )

    # COMPRESSION TEST: The FPGA ignores winner_index[10] for these reads, so a
    # 2048-variable logical row is each 1024-entry MIF row repeated twice.
    return [row + row for row in folded_rows]


def compress_rows(
    matrix: Matrix, capacity: int
) -> Tuple[Matrix, List[List[int]], int, int]:
    packed_rows: Matrix = []
    column_rows: List[List[int]] = []
    retained = 0
    dropped = 0

    for source_row in matrix:
        candidates = [
            (abs(value), -column, column, value)
            for column, value in enumerate(source_row)
            if value != 0
        ]
        candidates.sort(reverse=True)
        selected = candidates[:capacity]
        dropped += len(candidates) - len(selected)
        retained += len(selected)

        # COMPRESSION TEST: Keep the file ABI fixed at 256 values per row.
        # Lower retention capacities create trailing zero slots, not shorter
        # CSV rows.
        packed = [0] * ROW_CAPACITY
        columns = [INVALID_COLUMN] * ROW_CAPACITY
        for packed_index, (_, _, source_column, value) in enumerate(
            sorted(selected, key=lambda item: item[2])
        ):
            packed[packed_index] = value
            columns[packed_index] = source_column
        packed_rows.append(packed)
        column_rows.append(columns)

    # COMPRESSION TEST: Previous bitmap generation remains as a disabled
    # reference:
    # masks = [[0] * (ENGINE_COUNT // MASK_WORD_BITS) for _ in matrix]
    # for row, source_columns in enumerate(column_rows):
    #     for column in source_columns:
    #         if column != INVALID_COLUMN:
    #             masks[row][column // MASK_WORD_BITS] |= 1 << (column % MASK_WORD_BITS)
    return packed_rows, column_rows, retained, dropped


def write_matrix(path: Path, rows: Matrix) -> None:
    with path.open("w", newline="", encoding="ascii") as stream:
        csv.writer(stream).writerows(rows)


def write_masks(path: Path, rows: List[List[int]]) -> None:
    # COMPRESSION TEST: Retained for the prior bitmap experiment only.
    with path.open("w", newline="", encoding="ascii") as stream:
        writer = csv.writer(stream)
        for row in rows:
            writer.writerow([f"0x{word:08x}" for word in row])


def write_input(
    destination: Path,
    matrix: Matrix,
    initial_fields: List[int],
    biases: List[int],
    hyperparameters: List[Tuple[str, object]],
    compressed: Matrix | None = None,
    compressed_columns: List[List[int]] | None = None,
) -> None:
    destination.mkdir(parents=True, exist_ok=True)
    # COMPRESSION TEST: A compressed input deliberately contains no dense
    # weights.csv, so the C++ run cannot read from the original matrix.
    if compressed is None:
        write_matrix(destination / "weights.csv", matrix)
    with (destination / "biases.csv").open(
        "w", newline="", encoding="ascii"
    ) as stream:
        csv.writer(stream).writerow(biases)
    with (destination / "init_local_fields.csv").open(
        "w", newline="", encoding="ascii"
    ) as stream:
        csv.writer(stream).writerow(initial_fields)
    with (destination / "hyperparameters.csv").open(
        "w", newline="", encoding="ascii"
    ) as stream:
        csv.writer(stream).writerows(hyperparameters)
    (destination / "result_columns.csv").write_text(
        "run,tabu_depth_index,start_index,tabu_depth,kind,one_probability,"
        "starting_active_one_count,instance_dir,active_variable_count,engine_size,"
        "formulation,max_iterations,batch_seed,hardware_random_seed,"
        "hardware_random_seed_hex,starting_state_hex,global_min_known,best_trial,"
        "best_state_hex,ising_energy,hovering_energy,status\n",
        encoding="ascii",
    )
    if compressed is not None and compressed_columns is not None:
        write_matrix(destination / "compressed_weights.csv", compressed)
        write_matrix(destination / "compressed_columns.csv", compressed_columns)


def parse_args() -> argparse.Namespace:
    parser = argparse.ArgumentParser(
        description="Convert FPGA MIF data into dense and fixed-entry inputs."
    )
    # COMPRESSION TEST: The physical compressed row remains 256 slots because
    # CompressedRow is compiled for that width. A lower limit intentionally
    # leaves trailing slots zero, making the representation lossy.
    parser.add_argument(
        "--row-capacity",
        type=int,
        default=ROW_CAPACITY,
        choices=range(1, ROW_CAPACITY + 1),
        help="Number of highest-magnitude nonzero weights retained per row (1..256)",
    )
    return parser.parse_args()


def main() -> None:
    args = parse_args()
    repository = Path(__file__).resolve().parents[1]
    memory_directory = (
        repository / "tempqiart" / "software" / "app" / "memory_files"
    )
    output_root = Path(__file__).resolve().parent
    dense_output = output_root / "mif_input_dense"
    compressed_output = output_root / "mif_input_compressed"

    _, state_depth, state_values = read_mif(memory_directory / "state_ram.mif")
    if state_depth != 1024:
        raise ValueError("Expected state_ram.mif depth 1024")
    state = state_values.get(0, 0)
    starting_state_hex = f"{state:0512x}"

    _, h_depth, h_values = read_mif(memory_directory / "h_init_values_28bit.mif")
    if h_depth != ENGINE_COUNT:
        raise ValueError("Expected 2048 initial local fields")
    initial_fields = [
        signed(h_values.get(index, 0) & 0x0FFFFFFF, 28)
        for index in range(ENGINE_COUNT)
    ]

    _, hyper_depth, raw_hyper = read_mif(
        memory_directory / "hyper_p_init_values_32bit.mif"
    )
    if hyper_depth != 32:
        raise ValueError("Expected 32 hyperparameters")
    hyper = [
        raw_hyper.get(index, 0) & 0xFFFFFFFF for index in range(hyper_depth)
    ]
    active_count = hyper[7] & 0xFFF

    matrix = read_hardware_matrix(memory_directory / "sym_mtrix_bank")
    if len(matrix) != ENGINE_COUNT or any(
        len(row) != ENGINE_COUNT for row in matrix
    ):
        raise ValueError("Expanded QUBO matrix is not 2048x2048")

    # COMPRESSION TEST: Derive linear terms so the exported starting state and
    # initial fields satisfy h = W*x+b without altering the MIF field values.
    biases = []
    for row, initial_field in zip(matrix, initial_fields):
        field_sum = sum(
            row[column] for column in range(active_count)
            if (state >> column) & 1
        )
        biases.append(initial_field - field_sum)

    common_hyperparameters = [
        ("key", "value"),
        ("format_version", 1),
        ("engine_size", ENGINE_COUNT),
        ("weight_convention", "folded_mif"),
        ("active_variable_count", active_count),
        ("max_iterations", hyper[0]),
        ("tabu_depth", hyper[1]),
        ("random_seed", hyper[3]),
        ("e_off_delta", signed(hyper[4], 18)),
        ("init_ising_energy", signed(hyper[2], 32)),
        ("qubo_constant", signed(hyper[5], 32)),
        ("global_min", signed(hyper[6], 32)),
        ("batch_seed", 987654321),
        ("random_start_count", 10),
        ("tabu_depth_count", 10),
        ("tabu_depth_min", 5),
        ("tabu_depth_max", 512),
        ("probability_start", 0.05),
        ("probability_end", 0.9),
        ("fresh_hardware_seed_per_run", 1),
        ("starting_state_hex", starting_state_hex),
        ("instance_dir", "fpga_memory_files"),
        ("formulation", "folded_mif_directed"),
        ("problem_type", "uav"),
    ]

    compressed, compressed_columns, retained, dropped = compress_rows(
        matrix, args.row_capacity
    )

    for path in (dense_output, compressed_output):
        if path.exists():
            shutil.rmtree(path)
    write_input(
        dense_output,
        matrix,
        initial_fields,
        biases,
        common_hyperparameters,
    )
    write_input(
        compressed_output,
        matrix,
        initial_fields,
        biases,
        common_hyperparameters,
        compressed,
        compressed_columns,
    )

    max_nonzero_row = max(sum(value != 0 for value in row) for row in matrix)
    metadata = (
        f"source_matrix=2048x2048\n"
        f"folded_storage_source=2048 rows x 1024 stored columns\n"
        f"compressed_shape=2048x{ROW_CAPACITY}\n"
        f"selected_weights_per_row_limit={args.row_capacity}\n"
        f"mapping=256 fixed original-column tags compared in parallel\n"
        f"fpga_active_variable_count={active_count}\n"
        f"retained_directed_weights={retained}\n"
        f"dropped_directed_weights={dropped}\n"
        f"maximum_nonzero_weights_per_expanded_row={max_nonzero_row}\n"
    )
    (dense_output / "mif_conversion_metadata.txt").write_text(
        metadata, encoding="ascii"
    )
    (compressed_output / "mif_conversion_metadata.txt").write_text(
        metadata, encoding="ascii"
    )
    print(
        f"Created dense and compressed 2048-engine inputs; "
        f"retained={retained}, dropped={dropped}, "
        f"max_nonzero_row={max_nonzero_row}"
    )
    print(f"Dense: {dense_output}")
    print(f"Compressed: {compressed_output}")


if __name__ == "__main__":
    main()
