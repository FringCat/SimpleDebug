#!/usr/bin/env python3
"""Plottable SRAM variables from DWARF + firmware-correct motor.* addresses."""
from __future__ import annotations

import importlib.util
import re
import struct
import subprocess
import sys
from pathlib import Path
from typing import Dict, List, Optional, Set, Tuple

REPO_ROOT = Path(__file__).resolve().parents[2]
SCRIPT_DIR = Path(__file__).resolve().parent
OFFSET_SRC = SCRIPT_DIR / "motor_offset_table.c"
OFFSET_OBJ = SCRIPT_DIR / ".motor_offset_table.o"
DWARF_MOD = SCRIPT_DIR / "elf_dwarf_vars.py"

FIRMWARE_CFLAGS = [
    "-DSTM32G474xx",
    "-DUSE_HAL_DRIVER",
    "-mcpu=cortex-m4",
    "-mfpu=fpv4-sp-d16",
    "-mfloat-abi=hard",
    "-Os",
    "-g2",
    "-std=gnu11",
]
FIRMWARE_INCLUDES = [
    f"-I{REPO_ROOT}",
    f"-I{REPO_ROOT}/FOC",
    f"-I{REPO_ROOT}/others",
    f"-I{REPO_ROOT}/Drivers/CMSIS/DSP/Include",
    f"-I{REPO_ROOT}/Core/Inc",
    f"-I{REPO_ROOT}/cmake/stm32cubemx/../../Drivers/STM32G4xx_HAL_Driver/Inc",
    f"-I{REPO_ROOT}/cmake/stm32cubemx/../../Drivers/STM32G4xx_HAL_Driver/Inc/Legacy",
    f"-I{REPO_ROOT}/cmake/stm32cubemx/../../Drivers/CMSIS/Device/ST/STM32G4xx/Include",
    f"-I{REPO_ROOT}/cmake/stm32cubemx/../../Drivers/CMSIS/Include",
]

PID_FIELDS = {
    "KP", "KI", "KD", "error", "Output", "last_error", "last_feedback",
    "This_I", "Last_I",
}

Row = Tuple[str, int, int, str, str]  # name, addr, size, kind, source

RE_SYM_SUFFIX_NUM = re.compile(r"\.\d+$")


def sym_off_to_path(sym: str) -> str | None:
    if not sym.startswith("sym_off_"):
        return None
    rest = sym[len("sym_off_") :]
    for prefix, dot in (
        ("MotorAlg_", "motor.MotorAlg."),
        ("MotorData_", "motor.MotorData."),
        ("MotorConfig_", "motor.MotorConfig."),
    ):
        if not rest.startswith(prefix):
            continue
        tail = rest[len(prefix) :]
        if tail == "base" or tail.endswith("_base"):
            return None
        for field in PID_FIELDS:
            suf = "_" + field
            if tail.endswith(suf):
                block = tail[: -len(suf)]
                return dot + block + "." + field
        return dot + tail
    return None


def motor_field_source(path: str) -> str:
    if path.startswith("motor.MotorAlg."):
        return "FOC/foc_alg.c"
    if path.startswith("motor.MotorConfig."):
        return "FOC/foc_alg.h"
    if path.startswith("motor.MotorData."):
        return "FOC/foc_alg.c"
    if path.startswith("motor.MotorDrv."):
        return "FOC/foc_drv.c"
    if path.startswith("motor."):
        return "Core/Src/main.c"
    return "FOC/foc_alg.c"


def motor_fields_from_layout() -> Dict[str, int]:
    gcc = "arm-none-eabi-gcc"
    nm = "arm-none-eabi-nm"
    objcopy = "arm-none-eabi-objcopy"
    ro_bin = SCRIPT_DIR / ".motor_offset_rodata.bin"
    cmd = [gcc, *FIRMWARE_CFLAGS, *FIRMWARE_INCLUDES, "-c", "-o", str(OFFSET_OBJ), str(OFFSET_SRC)]
    try:
        subprocess.run(cmd, check=True, capture_output=True, text=True)
        subprocess.run(
            [objcopy, "-O", "binary", "--only-section=.rodata", str(OFFSET_OBJ), str(ro_bin)],
            check=True,
            capture_output=True,
        )
        ro = ro_bin.read_bytes()
        out = subprocess.check_output([nm, str(OFFSET_OBJ)], text=True)
    except (subprocess.CalledProcessError, FileNotFoundError) as e:
        print(f"elf_vars: motor offset compile failed: {e}", file=sys.stderr)
        return {}

    fields: Dict[str, int] = {}
    for line in out.splitlines():
        m = re.match(r"([0-9a-fA-F]+)\s+\w+\s+(sym_off_\S+)", line.strip())
        if not m:
            continue
        sym_loc = int(m.group(1), 16)
        path = sym_off_to_path(m.group(2))
        if not path or sym_loc + 4 > len(ro):
            continue
        fields[path] = struct.unpack_from("<I", ro, sym_loc)[0]
    return fields


def parse_symtab(elf: str) -> List[Tuple[str, int, int]]:
    out = subprocess.check_output(
        ["arm-none-eabi-readelf", "-Ws", elf], text=True, stderr=subprocess.DEVNULL
    )
    rows: List[Tuple[str, int, int]] = []
    for line in out.splitlines():
        m = re.match(
            r"\s*\d+:\s+([0-9a-fA-F]+)\s+([0-9a-fA-F]+)\s+OBJECT\s+(\w+)\s+\w+\s+\d+\s+(\S+)",
            line,
        )
        if not m:
            continue
        addr = int(m.group(1), 16)
        size = int(m.group(2), 16)
        bind = m.group(3)
        name = m.group(4)
        if bind not in ("GLOBAL", "LOCAL", "WEAK"):
            continue
        if not (0x20000000 <= addr < 0x20100000):
            continue
        if size == 0 or name.startswith("_"):
            continue
        rows.append((name, addr, size))
    return rows


def kind_for_size(size: int) -> str:
    if size == 4:
        return "float"
    if size in (1, 2, 8):
        return "int"
    return "int"


def is_linker_suffix_name(name: str) -> bool:
    return bool(RE_SYM_SUFFIX_NUM.search(name))


def name_preference_key(name: str) -> tuple:
    return (
        1 if is_linker_suffix_name(name) else 0,
        0 if "." in name else 1,
        len(name),
        name,
    )


def symtab_source_hint(name: str) -> str:
    if name.startswith("motor"):
        return "Core/Src/main.c"
    if name.startswith("hadc"):
        return "Core/Src/adc.c"
    if name.startswith("htim"):
        return "Core/Src/tim.c"
    if name.startswith("hspi"):
        return "Core/Src/spi.c"
    if name.startswith("hfdcan"):
        return "Core/Src/fdcan.c"
    if "can_handler" in name:
        return "others/can_handler.c"
    if name.startswith("fsm_"):
        return "others/fsm.c"
    if name == "isoffset_done":
        return "Core/Src/main.c"
    return "globals"


def load_dwarf_rows(elf: Path) -> List[Row]:
    if not DWARF_MOD.is_file():
        return []
    spec = importlib.util.spec_from_file_location("elf_dwarf_vars", DWARF_MOD)
    if spec is None or spec.loader is None:
        return []
    mod = importlib.util.module_from_spec(spec)
    sys.modules[spec.name] = mod
    spec.loader.exec_module(mod)
    try:
        return mod.list_dwarf_variables(elf)
    except Exception as e:
        print(f"elf_vars: DWARF parse failed: {e}", file=sys.stderr)
        return []


def find_dwarf_motor_base(rows: List[Row], motor_addr: Optional[int]) -> Optional[int]:
    for name, addr, _, _, _ in rows:
        if name in ("motor", "motor.motor_number") and (
            motor_addr is None or addr == motor_addr
        ):
            return addr
    if motor_addr is not None:
        return motor_addr
    return None


def collect_all_variables(elf: str) -> List[Row]:
    symtab = parse_symtab(elf)
    motor_addr = next((addr for name, addr, _ in symtab if name == "motor"), None)
    dwarf_rows = load_dwarf_rows(Path(elf))
    dwarf_motor_base = find_dwarf_motor_base(dwarf_rows, motor_addr)

    seen: Set[Tuple[str, int]] = set()
    by_addr: Dict[int, Row] = {}

    def add(name: str, addr: int, size: int, kind: str, source: str) -> None:
        if size not in (1, 2, 4, 8):
            return
        if is_linker_suffix_name(name):
            return
        key = (name, addr)
        if key in seen:
            return
        if addr in by_addr:
            old = by_addr[addr]
            if name_preference_key(name) >= name_preference_key(old[0]):
                return
            seen.discard((old[0], addr))
        seen.add(key)
        by_addr[addr] = (name, addr, size, kind, source)

    for name, addr, size, kind, src in dwarf_rows:
        if name.startswith("motorconfig."):
            continue
        if name.startswith("motor.") and motor_addr is not None and dwarf_motor_base is not None:
            rel = addr - dwarf_motor_base
            if rel < 0 or rel > 0x10000:
                continue
            add(name, motor_addr + rel, size, kind, src or motor_field_source(name))
            continue
        if name == "motorconfig":
            continue
        add(name, addr, size, kind, src)

    for name, addr, size in symtab:
        if name in ("motor", "motorconfig"):
            continue
        if addr in by_addr:
            continue
        add(name, addr, size, kind_for_size(size), symtab_source_hint(name))

    out_rows = list(by_addr.values())
    out_rows.sort(key=lambda r: (r[4].lower(), r[0].lower()))
    return out_rows


def main() -> int:
    if len(sys.argv) < 2:
        print("usage: elf_vars.py <elf>", file=sys.stderr)
        return 1
    elf = sys.argv[1]
    rows = collect_all_variables(elf)
    if not rows:
        print("elf_vars: no symbols", file=sys.stderr)
        return 1
    for name, addr, size, kind, src in rows:
        print(f"{name}\t0x{addr:08X}\t{size}\t{kind}\t{src}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
