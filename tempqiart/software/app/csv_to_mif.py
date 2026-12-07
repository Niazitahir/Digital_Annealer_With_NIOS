#!/usr/bin/env python3
"""Convert dense structure CSV files into the GUI's MIF memory layout."""

from __future__ import annotations

import argparse
import csv
import re
from pathlib import Path
from typing import Iterable, Sequence


INIT_H_COUNT = 2048
INIT_H_WIDTH = 28
HYPERPARAM_COUNT = 32
HYPERPARAM_WIDTH = 32
STATE_SLOT_COUNT = 1024
STATE_WIDTH = 2048
QUBO_BANK_COUNT = 1024
QUBO_BANK_WIDTH = 1024
QUBO_WORD_WIDTH = 10

INPUT_ALIASES = {
    "init_h": (
        "h_init_values_28bit.csv",
        "init_h.csv",
        "h_init.csv",
        "initial_h.csv",
    ),
    "hyper_params": (
        "hyper_p_init_values_32bit.csv",
        "hyper_params.csv",
        "hyperparameters.csv",
    ),
    "state_ram": (
        "state_ram.csv",
        "state.csv",
    ),
    "qubo": (
        "qubo_matrix.csv",
        "qubo.csv",
        "sym_matrix.csv",
    ),
}


def parse_integer(value: str, source: Path, row: int, column: int) -> int:
    """Parse decimal or prefixed hexadecimal/binary integer CSV data."""
    token = value.strip()
    if not token:
        raise ValueError(f"{source}: row {row}, column {column} is empty")

    try:
        if re.fullmatch(r"[+-]?0[xX][0-9a-fA-F]+", token):
            return int(token, 16)
        if re.fullmatch(r"[+-]?0[bB][01]+", token):
            return int(token, 2)
        return int(token, 10)
    except ValueError as error:
        raise ValueError(
            f"{source}: row {row}, column {column} is not an integer: {token!r}"
        ) from error


def read_dense_csv(path: Path) -> list[list[int]]:
    """Read a dense numeric CSV, allowing one text header row."""
    with path.open("r", encoding="utf-8-sig", newline="") as stream:
        rows = [
            [cell.strip() for cell in row]
            for row in csv.reader(stream)
            if any(cell.strip() and not cell.lstrip().startswith("#") for cell in row)
        ]

    if not rows:
        raise ValueError(f"{path}: CSV contains no data")

    def row_is_numeric(row: Sequence[str]) -> bool:
        try:
            for column, cell in enumerate(row, start=1):
                parse_integer(cell, path, 1, column)
            return True
        except ValueError:
            return False

    if not row_is_numeric(rows[0]):
        rows = rows[1:]
    if not rows:
        raise ValueError(f"{path}: CSV contains a header but no numeric data")

    width = len(rows[0])
    if width == 0:
        raise ValueError(f"{path}: first numeric row has no values")

    table: list[list[int]] = []
    for row_number, row in enumerate(rows, start=1):
        if len(row) != width:
            raise ValueError(
                f"{path}: row {row_number} has {len(row)} columns; expected {width}"
            )
        table.append(
            [
                parse_integer(cell, path, row_number, column_number)
                for column_number, cell in enumerate(row, start=1)
            ]
        )
    return table


def unsigned_word(value: int, width: int, source: str) -> int:
    mask = (1 << width) - 1
    minimum = -(1 << (width - 1))
    if value < minimum or value > mask:
        raise ValueError(
            f"{source}: value {value} does not fit in a signed or raw {width}-bit word"
        )
    return value & mask


def write_mif(path: Path, width: int, depth: int, values: Sequence[int]) -> None:
    """Write an Intel MIF using HEX ranges for consecutive equal values."""
    if len(values) != depth:
        raise ValueError(f"{path}: expected {depth} words, received {len(values)}")

    digits = (width + 3) // 4
    address_digits = max(1, (depth - 1).bit_length() + 3 >> 2)
    lines = [
        f"WIDTH={width};",
        f"DEPTH={depth};",
        "",
        "ADDRESS_RADIX=HEX;",
        "DATA_RADIX=HEX;",
        "",
        "CONTENT BEGIN",
    ]

    start = 0
    while start < depth:
        end = start
        while end + 1 < depth and values[end + 1] == values[start]:
            end += 1
        encoded = f"{values[start]:0{digits}X}"
        if start == end:
            address = f"{start:0{address_digits}X}"
        else:
            address = (
                f"[{start:0{address_digits}X}..{end:0{address_digits}X}]"
            )
        lines.append(f"    {address} : {encoded};")
        start = end + 1

    lines.append("END;")
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text("\n".join(lines) + "\n", encoding="ascii")


def pad_vector(
    table: Sequence[Sequence[int]], count: int, width: int, source: Path
) -> list[int]:
    values = [value for row in table for value in row]
    if len(values) > count:
        raise ValueError(f"{source}: contains {len(values)} values; maximum is {count}")
    values.extend([0] * (count - len(values)))
    return [
        unsigned_word(value, width, f"{source}: value {index}")
        for index, value in enumerate(values)
    ]


def pack_state(table: Sequence[Sequence[int]], width: int, source: Path) -> list[int]:
    """Pack either 32-bit state words or a bit vector into slot zero."""
    values = [value for row in table for value in row]
    word_count = (width + 31) // 32

    if len(values) == 1:
        return unsigned_word(values[0], width, str(source))

    if len(values) == width:
        packed = 0
        for bit, value in enumerate(values):
            if value not in (0, 1):
                raise ValueError(
                    f"{source}: bit-vector value at index {bit} is {value}; expected 0 or 1"
                )
            packed |= value << bit
        return packed

    if len(values) <= word_count:
        packed = 0
        for index, value in enumerate(values):
            packed |= unsigned_word(
                value, 32, f"{source}: state word {index}"
            ) << (32 * index)
        return packed

    raise ValueError(
        f"{source}: expected at most {word_count} 32-bit words, "
        f"exactly {width} bits, or one raw {width}-bit value; "
        f"received {len(values)} values"
    )


def find_input(directory: Path, key: str) -> Path:
    for filename in INPUT_ALIASES[key]:
        candidate = directory / filename
        if candidate.is_file():
            return candidate
    expected = ", ".join(INPUT_ALIASES[key])
    raise FileNotFoundError(f"Missing {key} CSV in {directory}; expected one of: {expected}")


def qubo_banks(
    matrix: Sequence[Sequence[int]],
    bank_count: int,
    columns: int,
    source: Path,
) -> Iterable[list[int]]:
    """Map logical matrix rows onto each twin engine bank."""
    if len(matrix) > bank_count * 2:
        raise ValueError(
            f"{source}: contains {len(matrix)} rows; maximum is {bank_count * 2}"
        )

    if any(len(row) > columns for row in matrix):
        raise ValueError(f"{source}: a QUBO row exceeds {columns} columns")

    for bank in range(bank_count):
        values = [0] * (columns * 2)
        if bank < len(matrix):
            values[: len(matrix[bank])] = [
                unsigned_word(
                    value,
                    QUBO_WORD_WIDTH,
                    f"{source}: row {bank}, column {column}",
                )
                for column, value in enumerate(matrix[bank])
            ]

        high_row = bank + bank_count
        if high_row < len(matrix):
            values[columns : columns + len(matrix[high_row])] = [
                unsigned_word(
                    value,
                    QUBO_WORD_WIDTH,
                    f"{source}: row {high_row}, column {column}",
                )
                for column, value in enumerate(matrix[high_row])
            ]
        yield values


def convert_structure(
    input_dir: Path,
    output_dir: Path,
    init_h_path: Path | None = None,
    hyper_params_path: Path | None = None,
    state_ram_path: Path | None = None,
    qubo_path: Path | None = None,
    *,
    init_h_count: int = INIT_H_COUNT,
    hyperparam_count: int = HYPERPARAM_COUNT,
    state_depth: int = STATE_SLOT_COUNT,
    state_width: int = STATE_WIDTH,
    bank_count: int = QUBO_BANK_COUNT,
    bank_columns: int = QUBO_BANK_WIDTH,
) -> list[Path]:
    """Convert one structure directory and return the generated file paths."""
    sources = {
        "init_h": init_h_path or find_input(input_dir, "init_h"),
        "hyper_params": hyper_params_path or find_input(input_dir, "hyper_params"),
        "state_ram": state_ram_path or find_input(input_dir, "state_ram"),
        "qubo": qubo_path or find_input(input_dir, "qubo"),
    }

    init_h = pad_vector(
        read_dense_csv(sources["init_h"]),
        init_h_count,
        INIT_H_WIDTH,
        sources["init_h"],
    )
    hyper_params = pad_vector(
        read_dense_csv(sources["hyper_params"]),
        hyperparam_count,
        HYPERPARAM_WIDTH,
        sources["hyper_params"],
    )
    state_value = pack_state(
        read_dense_csv(sources["state_ram"]), state_width, sources["state_ram"]
    )
    state = [state_value] + [0] * (state_depth - 1)
    matrix = read_dense_csv(sources["qubo"])

    generated = []
    init_h_output = output_dir / "h_init_values_28bit.mif"
    hyper_output = output_dir / "hyper_p_init_values_32bit.mif"
    state_output = output_dir / "state_ram.mif"
    write_mif(init_h_output, INIT_H_WIDTH, init_h_count, init_h)
    write_mif(hyper_output, HYPERPARAM_WIDTH, hyperparam_count, hyper_params)
    write_mif(state_output, state_width, state_depth, state)
    generated.extend((init_h_output, hyper_output, state_output))

    bank_dir = output_dir / "sym_mtrix_bank"
    for bank, values in enumerate(
        qubo_banks(matrix, bank_count, bank_columns, sources["qubo"])
    ):
        bank_path = bank_dir / f"sym_matrix_bank_{bank:04d}.mif"
        write_mif(bank_path, QUBO_WORD_WIDTH, bank_columns * 2, values)
        generated.append(bank_path)

    return generated


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        description="Convert dense structure CSV files into Digital Annealer MIF files."
    )
    parser.add_argument(
        "input_dir",
        type=Path,
        help="Directory containing init_h, hyperparameter, state, and QUBO CSV files",
    )
    parser.add_argument(
        "-o",
        "--output-dir",
        type=Path,
        help="Output directory (default: INPUT_DIR/mif)",
    )
    parser.add_argument("--init-h", type=Path, help="Override the initial-h CSV path")
    parser.add_argument(
        "--hyper-params", type=Path, help="Override the hyperparameter CSV path"
    )
    parser.add_argument(
        "--state-ram", type=Path, help="Override the state RAM CSV path"
    )
    parser.add_argument("--qubo", type=Path, help="Override the QUBO matrix CSV path")
    return parser


def main() -> int:
    args = build_parser().parse_args()
    input_dir = args.input_dir.resolve()
    if not input_dir.is_dir():
        raise NotADirectoryError(input_dir)

    output_dir = (args.output_dir or input_dir / "mif").resolve()
    generated = convert_structure(
        input_dir,
        output_dir,
        args.init_h,
        args.hyper_params,
        args.state_ram,
        args.qubo,
    )
    print(
        f"Created {len(generated)} MIF files in {output_dir}; "
        f"QUBO directory: {output_dir / 'sym_mtrix_bank'}"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
