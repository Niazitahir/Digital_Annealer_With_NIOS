#!/usr/bin/env python3
"""Focused tests for the structure CSV to MIF converter."""

import re
import tempfile
import unittest
from pathlib import Path

import csv_to_mif


def read_generated_mif(path: Path) -> dict[int, int]:
    text = re.sub(r"--.*", "", path.read_text(encoding="ascii"))
    content = re.search(r"CONTENT BEGIN(.*?)END;", text, re.DOTALL)
    assert content is not None
    memory = {}
    for statement in content.group(1).split(";"):
        left, right = statement.split(":", 1)
        encoded_range = left.strip()
        value = int(right.strip(), 16)
        if encoded_range.startswith("["):
            first, last = encoded_range[1:-1].split("..")
            for address in range(int(first, 16), int(last, 16) + 1):
                memory[address] = value
        else:
            memory[int(encoded_range, 16)] = value
    return memory


class CsvToMifTests(unittest.TestCase):
    def test_dense_csv_accepts_header_and_negative_values(self):
        with tempfile.TemporaryDirectory() as temporary_dir:
            path = Path(temporary_dir) / "init_h.csv"
            path.write_text("h0,h1\n-2,510\n", encoding="utf-8")
            self.assertEqual(csv_to_mif.read_dense_csv(path), [[-2, 510]])
            self.assertEqual(csv_to_mif.pad_vector([[-2, 510]], 4, 10, path), [
                0x3FE,
                0x1FE,
                0,
                0,
            ])

    def test_state_accepts_bits_and_packs_little_endian(self):
        state = csv_to_mif.pack_state(
            [[1, 0, 1, 1]],
            4,
            Path("state_ram.csv"),
        )
        self.assertEqual(state, 0b1101)

    def test_qubo_rows_map_to_low_and_high_bank_halves(self):
        matrix = [[1, -2], [3, 4], [5, 6], [-7, 8]]
        banks = list(csv_to_mif.qubo_banks(matrix, 2, 2, Path("qubo_matrix.csv")))
        self.assertEqual(banks[0], [1, 0x3FE, 5, 6])
        self.assertEqual(banks[1], [3, 4, -7 & 0x3FF, 8])

    def test_conversion_generates_gui_layout_and_fixed_dimensions(self):
        with tempfile.TemporaryDirectory() as temporary_dir:
            input_dir = Path(temporary_dir) / "structure"
            output_dir = Path(temporary_dir) / "mif"
            input_dir.mkdir()
            (input_dir / "init_h.csv").write_text("-1,2\n", encoding="utf-8")
            (input_dir / "hyper_params.csv").write_text("7,0xFFFFFFFF\n", encoding="utf-8")
            (input_dir / "state_ram.csv").write_text("1,0,1,0\n", encoding="utf-8")
            (input_dir / "qubo_matrix.csv").write_text("1,-2\n3,4\n5,6\n7,8\n", encoding="utf-8")

            generated = csv_to_mif.convert_structure(
                input_dir,
                output_dir,
                init_h_count=4,
                hyperparam_count=2,
                state_depth=4,
                state_width=4,
                bank_count=2,
                bank_columns=2,
            )

            self.assertEqual(len(generated), 5)
            h_memory = read_generated_mif(output_dir / "h_init_values_28bit.mif")
            self.assertEqual(h_memory[0], 0xFFFFFFF)
            self.assertEqual(h_memory[1], 2)
            self.assertEqual(h_memory[3], 0)

            state_memory = read_generated_mif(output_dir / "state_ram.mif")
            self.assertEqual(state_memory[0], 0b0101)
            self.assertEqual(state_memory[3], 0)

            first_bank = read_generated_mif(
                output_dir / "sym_mtrix_bank" / "sym_matrix_bank_0000.mif"
            )
            self.assertEqual(first_bank[0], 1)
            self.assertEqual(first_bank[1], 0x3FE)
            self.assertEqual(first_bank[2], 5)
            self.assertEqual(first_bank[3], 6)


if __name__ == "__main__":
    unittest.main()
