#!/usr/bin/env python3
"""Tkinter GUI for the Digital Annealer JTAG UART protocol."""

import ctypes
import os
import queue
import re
import struct
import threading
import time
import tkinter as tk
from tkinter import filedialog, messagebox, ttk

import intel_jtag_uart


SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))
MEM_FILES_DIR = os.path.join(SCRIPT_DIR, "memory_files")
WORD_COUNTS = {"init_h": 2048, "hyper_params": 32, "state_ram": 64}
QUBO_BANKS = 1024
QUBO_HALF_WORDS = 512
QUBO_BANKS_PER_ACK = 5


def parse_mif(path):
    with open(path, "r", encoding="utf-8", errors="replace") as stream:
        text = stream.read()
    text = re.sub(r"%.*?%", "", text, flags=re.DOTALL)
    text = re.sub(r"--.*", "", text)
    text = re.sub(r"//.*", "", text)
    data_radix = re.search(r"DATA_RADIX\s*=\s*([A-Za-z]+)", text, re.I)
    address_radix = re.search(r"ADDRESS_RADIX\s*=\s*([A-Za-z]+)", text, re.I)
    base = {"HEX": 16, "DEC": 10, "UNS": 10, "BIN": 2}.get(
        (data_radix.group(1).upper() if data_radix else "HEX"), 16
    )
    address_base = 16 if (address_radix and address_radix.group(1).upper() == "HEX") else 10
    content = re.search(r"CONTENT\s+BEGIN(.*?)END\s*;", text, re.I | re.S)
    if not content:
        return {}
    memory = {}
    for statement in content.group(1).split(";"):
        if ":" not in statement:
            continue
        left, right = (part.strip() for part in statement.split(":", 1))
        value = int(right, base)
        if left.startswith("[") and left.endswith("]"):
            start, end = left[1:-1].split("..")
            for address in range(int(start.strip(), address_base), int(end.strip(), address_base) + 1):
                memory[address] = value
        else:
            memory[int(left, address_base)] = value
    return memory


def load_words(path, count, mask):
    if not os.path.exists(path):
        raise FileNotFoundError(path)
    memory = parse_mif(path)
    return [memory.get(index, 0) & mask for index in range(count)]


def load_state_ram(path):
    memory = parse_mif(path)
    value = memory.get(0, 0)
    return [(value >> (32 * index)) & 0xFFFFFFFF for index in range(64)]


def load_qubo_group(directory, start_bank, end_bank):
    words = []
    for bank in range(start_bank, end_bank):
        path = os.path.join(directory, f"sym_matrix_bank_{bank:04d}.mif")
        memory = parse_mif(path) if os.path.exists(path) else {}
        words.extend(memory.get(index, 0) & 0x3FF for index in range(QUBO_HALF_WORDS))
        words.extend(memory.get(1024 + index, 0) & 0x3FF for index in range(QUBO_HALF_WORDS))
    return words


class JtagConnection:
    def __init__(self):
        self.device = intel_jtag_uart.intel_jtag_uart()
        self._read_buffer = bytearray()

    def write_all(self, data):
        write_fn = intel_jtag_uart.intel_jtag_uart.function_table["jtagatlantic_write"]["ptr"]
        flush_fn = intel_jtag_uart.intel_jtag_uart.function_table["jtagatlantic_flush"]["ptr"]
        sent = 0
        while sent < len(data):
            written = write_fn(
                self.device.handle,
                ctypes.c_char_p(data[sent:]),
                ctypes.c_uint(len(data) - sent),
            )
            if written < 0:
                raise ConnectionError("JTAG UART connection closed while writing")
            if written:
                sent += written
            else:
                time.sleep(0.001)
        flush_fn(self.device.handle)

    def _raw_read(self):
        available = self.device.bytes_available()
        if available <= 0:
            return b""
        buffer = ctypes.create_string_buffer(available)
        read_fn = intel_jtag_uart.intel_jtag_uart.function_table["jtagatlantic_read"]["ptr"]
        count = read_fn(self.device.handle, buffer, ctypes.c_uint(available))
        if count < 0:
            raise ConnectionError("JTAG UART connection closed while reading")
        return buffer.raw[:count]

    def read_lines(self, timeout=1.0):
        start = time.time()
        while time.time() - start < timeout:
            chunk = self._raw_read()
            if chunk:
                self._read_buffer.extend(chunk)
                if b"\n" in self._read_buffer or b"\r" in self._read_buffer:
                    break
            time.sleep(0.01)
        if not self._read_buffer:
            return []
        complete = re.split(b"[\r\n]", bytes(self._read_buffer), maxsplit=1)
        if len(complete) == 1:
            return []
        lines = [complete[0].decode(errors="replace")]
        remainder = complete[1]
        while remainder and remainder[:1] in (b"\r", b"\n"):
            remainder = remainder[1:]
        self._read_buffer = bytearray(remainder)
        return lines + self.read_lines(timeout=0)

    def close(self):
        self.device.close()


class AnnealerGui(tk.Tk):
    def __init__(self):
        super().__init__()
        self.title("Digital Annealer - JTAG UART")
        self.geometry("900x650")
        self.events = queue.Queue()
        self.worker = None
        self.stop_requested = threading.Event()
        self.paths = {
            "init_h": os.path.join(MEM_FILES_DIR, "h_init_values_28bit.mif"),
            "hyper_params": os.path.join(MEM_FILES_DIR, "hyper_p_init_values_32bit.mif"),
            "state_ram": os.path.join(MEM_FILES_DIR, "state_ram.mif"),
            "qubo": os.path.join(MEM_FILES_DIR, "sym_mtrix_bank"),
        }
        self._build_ui()
        self.after(100, self._drain_events)

    def _build_ui(self):
        files = ttk.LabelFrame(self, text="Memory files")
        files.pack(fill="x", padx=10, pady=10)
        labels = [("init_h", "Initial h"), ("hyper_params", "Hyperparameters"),
                  ("state_ram", "State RAM"), ("qubo", "QUBO bank directory")]
        self.entries = {}
        for row, (key, label) in enumerate(labels):
            ttk.Label(files, text=label, width=20).grid(row=row, column=0, padx=5, pady=4, sticky="w")
            value = tk.StringVar(value=self.paths[key])
            self.entries[key] = value
            ttk.Entry(files, textvariable=value, width=85).grid(row=row, column=1, padx=5, pady=4, sticky="ew")
            ttk.Button(files, text="Browse", command=lambda name=key: self._browse(name)).grid(
                row=row, column=2, padx=5, pady=4
            )
        files.columnconfigure(1, weight=1)

        controls = ttk.Frame(self)
        controls.pack(fill="x", padx=10)
        self.start_button = ttk.Button(controls, text="Connect and Run", command=self._start)
        self.start_button.pack(side="left")
        self.stop_button = ttk.Button(controls, text="Stop", command=self._stop, state="disabled")
        self.stop_button.pack(side="left", padx=8)
        self.progress = ttk.Progressbar(controls, maximum=QUBO_BANKS, length=300)
        self.progress.pack(side="left", padx=8)
        self.status = ttk.Label(controls, text="Ready")
        self.status.pack(side="left", padx=8)

        output_frame = ttk.LabelFrame(self, text="Nios output")
        output_frame.pack(fill="both", expand=True, padx=10, pady=10)
        self.output = tk.Text(output_frame, state="disabled", wrap="none")
        scrollbar = ttk.Scrollbar(output_frame, command=self.output.yview)
        self.output.configure(yscrollcommand=scrollbar.set)
        self.output.pack(side="left", fill="both", expand=True)
        scrollbar.pack(side="right", fill="y")
        self.protocol("WM_DELETE_WINDOW", self._close)

    def _browse(self, key):
        if key == "qubo":
            selected = filedialog.askdirectory(initialdir=self.entries[key].get())
        else:
            selected = filedialog.askopenfilename(initialdir=os.path.dirname(self.entries[key].get()),
                                                  filetypes=[("MIF files", "*.mif"), ("All files", "*.*")])
        if selected:
            self.entries[key].set(selected)

    def _log(self, message):
        self.events.put(("log", message))

    def _start(self):
        if self.worker and self.worker.is_alive():
            return
        self.stop_requested.clear()
        self.start_button.configure(state="disabled")
        self.stop_button.configure(state="normal")
        self.progress.configure(value=0)
        self.status.configure(text="Loading memory files...")
        paths = {key: value.get() for key, value in self.entries.items()}
        self.worker = threading.Thread(target=self._run_protocol, daemon=True)
        self.worker_paths = paths
        self.worker.start()

    def _stop(self):
        self.stop_requested.set()
        self.status.configure(text="Stopping...")

    def _run_protocol(self):
        connection = None
        try:
            init_h = load_words(self.worker_paths["init_h"], 2048, 0x0FFFFFFF)
            hyper_params = load_words(self.worker_paths["hyper_params"], 32, 0xFFFFFFFF)
            state_ram = load_state_ram(self.worker_paths["state_ram"])
            qubo_dir = self.worker_paths["qubo"]
            connection = JtagConnection()
            self._log("[+] Connected. Sending startup handshake.")
            connection.write_all(b"\x01")
            next_bank = 0
            while not self.stop_requested.is_set():
                lines = connection.read_lines()
                for line in lines:
                    line = line.strip()
                    if not line:
                        continue
                    self._log("[Nios] " + line)
                    if line == "init_h":
                        connection.write_all(struct.pack("<2048I", *init_h))
                    elif line == "hyper_params":
                        connection.write_all(struct.pack("<32I", *hyper_params))
                    elif line == "state_ram":
                        connection.write_all(struct.pack("<64I", *state_ram))
                    elif line == "qubo":
                        end = min(QUBO_BANKS_PER_ACK, QUBO_BANKS)
                        connection.write_all(struct.pack("<%dI" % ((end) * 1024), *load_qubo_group(qubo_dir, 0, end)))
                        next_bank = end
                        self.events.put(("progress", next_bank))
                    elif line.startswith("Done:") and next_bank < QUBO_BANKS:
                        end = min(next_bank + QUBO_BANKS_PER_ACK, QUBO_BANKS)
                        group = load_qubo_group(qubo_dir, next_bank, end)
                        connection.write_all(struct.pack("<%dI" % len(group), *group))
                        next_bank = end
                        self.events.put(("progress", next_bank))
                    elif "All operations completed" in line:
                        self.events.put(("done", "Completed"))
                        return
        except Exception as error:
            self.events.put(("error", str(error)))
        finally:
            if connection:
                connection.close()
            self.events.put(("finished", None))

    def _drain_events(self):
        try:
            while True:
                kind, value = self.events.get_nowait()
                if kind == "log":
                    self.output.configure(state="normal")
                    self.output.insert("end", value + "\n")
                    self.output.see("end")
                    self.output.configure(state="disabled")
                elif kind == "progress":
                    self.progress.configure(value=value)
                    self.status.configure(text=f"Transferred {value}/{QUBO_BANKS} QUBO banks")
                elif kind == "done":
                    self.status.configure(text=value)
                elif kind == "error":
                    self.status.configure(text="Error")
                    messagebox.showerror("UART error", value)
                elif kind == "finished":
                    self.start_button.configure(state="normal")
                    self.stop_button.configure(state="disabled")
        except queue.Empty:
            pass
        self.after(100, self._drain_events)

    def _close(self):
        self.stop_requested.set()
        self.destroy()


if __name__ == "__main__":
    AnnealerGui().mainloop()
