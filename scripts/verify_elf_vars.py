#!/usr/bin/env python3
"""Compare elf_vars.py motor.* addresses against firmware offsetof table."""
from __future__ import annotations

import subprocess
import sys
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[2]


def main() -> int:
    elf = sys.argv[1] if len(sys.argv) > 1 else str(REPO_ROOT / "build/Release/x1.elf")
    motor = 0
    for line in subprocess.check_output(["arm-none-eabi-nm", elf], text=True).splitlines():
        if line.endswith(" motor"):
            motor = int(line.split()[0], 16)
            break
    if motor == 0:
        print("motor symbol not found", file=sys.stderr)
        return 1

    out = subprocess.check_output(
        ["python3", str(REPO_ROOT / "tool/scripts/elf_vars.py"), elf], text=True
    )
    import struct

    obj = REPO_ROOT / "tool/scripts/.motor_offset_table.o"
    subprocess.run(
        [
            "arm-none-eabi-gcc",
            "-DSTM32G474xx",
            "-DUSE_HAL_DRIVER",
            "-mcpu=cortex-m4",
            "-mfpu=fpv4-sp-d16",
            "-mfloat-abi=hard",
            "-Os",
            "-g2",
            "-std=gnu11",
            f"-I{REPO_ROOT}",
            f"-I{REPO_ROOT}/FOC",
            f"-I{REPO_ROOT}/others",
            f"-I{REPO_ROOT}/Core/Inc",
            f"-I{REPO_ROOT}/cmake/stm32cubemx/../../Drivers/STM32G4xx_HAL_Driver/Inc",
            f"-I{REPO_ROOT}/cmake/stm32cubemx/../../Drivers/CMSIS/Device/ST/STM32G4xx/Include",
            f"-I{REPO_ROOT}/cmake/stm32cubemx/../../Drivers/CMSIS/Include",
            "-c",
            "-o",
            str(obj),
            str(REPO_ROOT / "tool/scripts/motor_offset_table.c"),
        ],
        check=True,
        capture_output=True,
    )
    ro_bin = Path("/tmp/motor_off_ro.bin")
    subprocess.run(
        ["arm-none-eabi-objcopy", "-O", "binary", "--only-section=.rodata", str(obj), str(ro_bin)],
        check=True,
    )
    ro = ro_bin.read_bytes()
    nm = subprocess.check_output(["arm-none-eabi-nm", str(obj)], text=True)

    checks = [
        ("motor.MotorAlg.IA", "sym_off_MotorAlg_IA"),
        ("motor.MotorAlg.Iq", "sym_off_MotorAlg_Iq"),
        ("motor.MotorAlg.angle", "sym_off_MotorAlg_angle"),
        ("motor.MotorAlg.angle_el", "sym_off_MotorAlg_angle_el"),
    ]
    print(f"motor @ 0x{motor:08X}\n")
    ok = True
    for path, sym in checks:
        elf_line = next((l for l in out.splitlines() if l.startswith(path + "\t")), None)
        nm_line = next((l for l in nm.splitlines() if sym in l), None)
        if not elf_line or not nm_line:
            print(f"MISSING {path}")
            ok = False
            continue
        elf_addr = int(elf_line.split("\t")[1], 16)
        sym_loc = int(nm_line.split()[0], 16)
        off = struct.unpack_from("<I", ro, sym_loc)[0]
        expect = motor + off
        status = "OK" if elf_addr == expect else "BAD"
        if status == "BAD":
            ok = False
        print(f"{status} {path}: elf=0x{elf_addr:08X} expect=0x{expect:08X} (motor+0x{off:X})")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
