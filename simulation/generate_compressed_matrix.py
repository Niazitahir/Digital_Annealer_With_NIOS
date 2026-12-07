import csv
import random
from pathlib import Path
from typing import Dict, List, Tuple


MATRIX_SIZE = 2048
COMPRESSED_SIZE = 512
# COMPRESSION TEST: New row-local format retains at most 256 values per
# original 1024-variable row. The 512x512 coordinate-remapping constants remain
# for comparison with the earlier experiment.
ROW_CAPACITY = 256
MASK_WORD_BITS = 32
WEIGHT_MIN = -100.0
WEIGHT_MAX = 100.0
SEED = 20261206

Address = Tuple[int, int]
AddressMap = Dict[Address, Address]
Matrix = List[List[float]]


def create_random_matrix(size: int, seed: int) -> Matrix:
    rng = random.Random(seed)
    matrix = [[0.0] * size for _ in range(size)]
    for row in range(size):
        for column in range(row + 1, size):
            value = rng.uniform(WEIGHT_MIN, WEIGHT_MAX)
            matrix[row][column] = value
            matrix[column][row] = value
    return matrix


def compress_matrix(
    original: Matrix, compressed_size: int
) -> Tuple[Matrix, AddressMap, float, int]:
    original_size = len(original)
    pair_capacity = compressed_size * (compressed_size - 1) // 2
    candidates = [
        (abs(original[row][column]), row, column, original[row][column])
        for row in range(original_size)
        for column in range(row + 1, original_size)
    ]
    candidates.sort(reverse=True)

    if len(candidates) <= pair_capacity:
        raise ValueError("Compressed matrix cannot hold fewer unique values than requested")

    kept = candidates[:pair_capacity]
    threshold = candidates[pair_capacity][0]
    retained_above_threshold = sum(
        magnitude > threshold for magnitude, _, _, _ in candidates
    )
    if retained_above_threshold != pair_capacity:
        raise ValueError("Magnitude ties prevent an exact threshold selection")

    compact = [[0.0] * compressed_size for _ in range(compressed_size)]
    compressed_positions = [
        (row, column)
        for row in range(compressed_size)
        for column in range(row + 1, compressed_size)
    ]
    address_map: AddressMap = {}

    for (_, original_row, original_column, value), (
        compact_row,
        compact_column,
    ) in zip(kept, compressed_positions):
        compact[compact_row][compact_column] = value
        compact[compact_column][compact_row] = value
        address_map[(original_row, original_column)] = (
            compact_row,
            compact_column,
        )
        address_map[(original_column, original_row)] = (
            compact_column,
            compact_row,
        )

    return compact, address_map, threshold, pair_capacity


def mapped_weight(
    original_address: Address,
    address_map: AddressMap,
    compressed: Matrix,
) -> float:
    compressed_address = address_map.get(original_address)
    if compressed_address is None:
        return 0.0
    row, column = compressed_address
    return compressed[row][column]


def compress_rows(
    original: Matrix, row_capacity: int
) -> Tuple[Matrix, List[List[int]], float, float]:
    size = len(original)
    degrees = [0] * size
    retained: List[set[int]] = [set() for _ in range(size)]
    candidates = [
        (abs(original[row][column]), row, column, original[row][column])
        for row in range(size)
        for column in range(row + 1, size)
    ]
    candidates.sort(reverse=True)

    selected: List[float] = []
    maximum_discarded = 0.0
    for magnitude, row, column, _ in candidates:
        if degrees[row] >= row_capacity or degrees[column] >= row_capacity:
            maximum_discarded = max(maximum_discarded, magnitude)
            continue
        retained[row].add(column)
        retained[column].add(row)
        degrees[row] += 1
        degrees[column] += 1
        selected.append(magnitude)

    if selected:
        minimum_selected = min(selected)
    else:
        minimum_selected = 0.0

    packed = [[0.0] * row_capacity for _ in range(size)]
    masks = [[0] * ((size + MASK_WORD_BITS - 1) // MASK_WORD_BITS)
             for _ in range(size)]
    for row in range(size):
        columns = sorted(retained[row])
        for packed_index, column in enumerate(columns):
            packed[row][packed_index] = original[row][column]
            masks[row][column // MASK_WORD_BITS] |= (
                1 << (column % MASK_WORD_BITS)
            )

    return packed, masks, minimum_selected, maximum_discarded


def write_matrix(path: Path, matrix: Matrix) -> None:
    with path.open("w", newline="") as file:
        writer = csv.writer(file)
        writer.writerows(matrix)


def write_address_map(path: Path, address_map: AddressMap) -> None:
    with path.open("w", newline="") as file:
        writer = csv.writer(file)
        writer.writerow(
            ["original_row", "original_column", "compressed_row", "compressed_column"]
        )
        for (original_row, original_column), (
            compressed_row,
            compressed_column,
        ) in sorted(address_map.items()):
            writer.writerow(
                [
                    original_row,
                    original_column,
                    compressed_row,
                    compressed_column,
                ]
            )


def write_mask(path: Path, masks: List[List[int]]) -> None:
    with path.open("w", newline="") as file:
        writer = csv.writer(file)
        for row in masks:
            writer.writerow([f"0x{word:08x}" for word in row])


def main() -> None:
    output = Path(__file__).parent / "test_input"
    output.mkdir(exist_ok=True)

    original = create_random_matrix(MATRIX_SIZE, SEED)
    # COMPRESSION TEST: Earlier 512x512 row/column remapping is retained here.
    # compressed, address_map, threshold, pair_capacity = compress_matrix(
    #     original, COMPRESSED_SIZE
    # )
    compressed, masks, minimum_selected, maximum_discarded = compress_rows(
        original, ROW_CAPACITY
    )

    write_matrix(output / "weights.csv", original)
    write_matrix(output / "compressed_weights.csv", compressed)
    # COMPRESSION TEST: The old full hashmap writer is intentionally inactive.
    # write_address_map(output / "address_map.csv", address_map)
    legacy_map = output / "address_map.csv"
    if legacy_map.exists():
        legacy_map.unlink()
    write_mask(output / "weight_masks.csv", masks)

    metadata = [
        ["key", "value"],
        ["original_size", MATRIX_SIZE],
        ["compressed_shape", f"{MATRIX_SIZE}x{ROW_CAPACITY}"],
        ["minimum_selected_magnitude", repr(minimum_selected)],
        ["maximum_discarded_magnitude", repr(maximum_discarded)],
        [
            "retained_directed_addresses",
            sum(mask.bit_count() for row in masks for mask in row),
        ],
        [
            "original_directed_non_diagonal_addresses",
            MATRIX_SIZE * (MATRIX_SIZE - 1),
        ],
        ["discarded_behavior", "unmapped addresses return 0"],
        ["selection_rule", "capacity-aware descending magnitude symmetric selection"],
        ["mask_storage_bits_per_row", MATRIX_SIZE],
        ["packed_weights_per_row", ROW_CAPACITY],
        ["random_seed", SEED],
    ]
    with (output / "compression_metadata.csv").open("w", newline="") as file:
        csv.writer(file).writerows(metadata)

    for row in range(MATRIX_SIZE):
        packed_index = 0
        for column in range(MATRIX_SIZE):
            present = bool(
                masks[row][column // MASK_WORD_BITS]
                & (1 << (column % MASK_WORD_BITS))
            )
            if present:
                if compressed[row][packed_index] != original[row][column]:
                    raise RuntimeError(
                        f"Packed lookup mismatch at ({row}, {column})"
                    )
                if not (
                    masks[column][row // MASK_WORD_BITS]
                    & (1 << (row % MASK_WORD_BITS))
                ):
                    raise RuntimeError(
                        f"Symmetry mismatch at ({row}, {column})"
                    )
                packed_index += 1
        if packed_index > ROW_CAPACITY:
            raise RuntimeError(f"Row {row} exceeds the compressed capacity")

    print(f"Created {MATRIX_SIZE}x{MATRIX_SIZE} random matrix")
    print(f"Created {MATRIX_SIZE}x{ROW_CAPACITY} compressed row storage")
    print(f"minimum_selected_magnitude={minimum_selected!r}")
    print(f"maximum_discarded_magnitude={maximum_discarded!r}")
    print(
        "Retained "
        f"{sum(mask.bit_count() for row in masks for mask in row)} "
        "directed off-diagonal addresses"
    )
    print(f"Output: {output}")


if __name__ == "__main__":
    main()
