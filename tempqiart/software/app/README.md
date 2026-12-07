# JUART & Memory Configuration

This directory contains the host transmission script for communicating with the Nios V / Digital Annealer processor over Intel JTAG UART via `niosv-shell` and `juart-terminal`.

## Files

- `uart_sender.py`: Python host script that spawns `niosv-shell -r "juart-terminal"` to stream `.mif` memory configurations directly to the FPGA
- `uart_gui.py`: Tkinter GUI for selecting memory files, starting the same JTAG UART transfer, and viewing Nios output
- `csv_to_mif.py`: Converts dense structure CSV files into the fixed MIF layout consumed by the GUI
- `test_csv_to_mif.py`: Standard-library unit tests for CSV parsing, signed values, state packing, and QUBO bank mapping
- `hello.cpp`: Embedded C++ application running on Nios V
- `memory_files/`: Directory containing source `.mif` memory initialization files:
  - `h_init_values_28bit.mif` (256 entries used)
  - `hyper_p_init_values_32bit.mif` (32 entries)
  - `state_ram.mif` (2048-bit wide slot 0)
  - `sym_mtrix_bank/sym_matrix_bank_0000.mif` ... `sym_matrix_bank_1023.mif` (1024 banks)

## Usage

1. **Default JTAG UART execution** (automatically connects via `niosv-shell -r juart-terminal`):
   ```bash
   python uart_sender.py
   ```

2. **Specify JTAG options** (optional cable/device selection):
   ```bash
   python uart_sender.py --cable "USB-BlasterII" --device 1
   ```

3. **Specify custom `.mif` files or directories**:
   ```bash
   python uart_sender.py --init-h memory_files/h_init_values_28bit.mif \
                         --hyper-params memory_files/hyper_p_init_values_32bit.mif \
                         --state-ram memory_files/state_ram.mif \
                         --sym-matrix-dir memory_files/sym_mtrix_bank
   ```

4. **Synthetic Test Pattern mode** (tests all pathways without requiring `.mif` files):
   ```bash
   python uart_sender.py -t
   ```

5. **Serial COM port fallback** (if hardware UART is used instead of JTAG UART):
   ```bash
   python uart_sender.py --serial-port COM3 --baud 115200
   ```

6. **GUI mode**:
   ```bash
   python uart_gui.py
   ```
   Select the four memory inputs, then click **Connect and Run**. The GUI uses
   the same binary handshake and grouped QUBO acknowledgements as
   `uart_test_simple.py`. Tkinter is included with standard Python
   installations; the Intel JTAG UART library and its native Intel tools are
   still required for hardware communication.

7. **Generate GUI MIF files from structure CSVs**:
   ```bash
   python csv_to_mif.py path\to\structure_csvs --output-dir path\to\generated_memory
   ```

   The input directory must contain these dense numeric CSV files:

   - `init_h.csv`: 1 to 2048 signed 28-bit values
   - `hyper_params.csv`: 1 to 32 signed/raw 32-bit values
   - `state_ram.csv`: up to 64 32-bit words, exactly 2048 state bits, or one
     raw 2048-bit value
   - `qubo_matrix.csv`: up to 2048 rows by 1024 columns

   A single optional text header row is allowed. Values can be decimal,
   `0x`-prefixed hexadecimal, or `0b`-prefixed binary. Short vectors and
   matrices are zero-padded to the hardware dimensions. Signed values are
   encoded as two's complement at their destination width.

   QUBO row `i` is the 1024-column weight row for logical engine `i`. Rows
   0-1023 are written to the low half of banks 0-1023, while rows 1024-2047
   are written to the high half. The script generates:

   - `h_init_values_28bit.mif`
   - `hyper_p_init_values_32bit.mif`
   - `state_ram.mif`
   - `sym_mtrix_bank/sym_matrix_bank_0000.mif` through
     `sym_matrix_bank_1023.mif`

   In the GUI, select the three generated files directly and select the
   generated `sym_mtrix_bank` directory as the QUBO bank directory. Longer
   descriptive input filenames are also accepted; run
   `python csv_to_mif.py --help` to see the explicit file override options.

## Communication Protocol

1. **`init_h`**:
   - Nios sends `init_h`
   - Host streams 256 words
   - Nios writes to `INITIAL_H_RAM` and replies `Done`

2. **`hyper_params`**:
   - Nios sends `hyper_params`
   - Host streams 32 words
   - Nios writes to `HYPERPARAM_RAM` and replies `Done`

3. **`state_ram`**:
   - Nios sends `state_ram`
   - Host streams 64 words (2048 bits for Slot 0)
   - Nios writes to `STATE_RAM` and replies `Done`

4. **`qubo`**:
   - Nios sends `qubo`
   - Host streams 512 words for Bank 0 low-half; Nios responds `Done: 1/2`
   - Host streams 512 words for Bank 0 high-half; Nios responds `Done: 1`
   - Loops through all 1024 banks
   - Nios prints `Complete` and outputs readback diagnostics.

## Requirements

- Intel Quartus Prime / Nios V command-line tools in PATH (`niosv-shell`)
- Python 3.x (standard library only; `pyserial` only needed if `--serial-port` fallback is used)