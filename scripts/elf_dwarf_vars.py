#!/usr/bin/env python3
"""List SRAM variables from ELF DWARF (J-Scope-style paths), via readelf."""
from __future__ import annotations

import re
import subprocess
import sys
from dataclasses import dataclass, field
from pathlib import Path
from typing import Dict, List, Optional, Set, Tuple

READELF = "arm-none-eabi-readelf"
RAM_LO = 0x20000000
RAM_HI = 0x20100000
MAX_STRUCT_DEPTH = 12
PLOT_SIZES = {1, 2, 4}


@dataclass
class Die:
    offset: int
    level: int
    tag: str
    attrs: Dict[str, str] = field(default_factory=dict)


@dataclass
class Member:
    name: str
    offset: int
    type_off: int


@dataclass
class TypeInfo:
    kind: str  # struct, float, int, uint, array, pointer, unknown
    size: int = 0
    members: List[Member] = field(default_factory=list)
    elem_type_off: int = 0


def run_readelf_info(elf: Path) -> str:
    return subprocess.check_output(
        [READELF, "--debug-dump=info", str(elf)],
        text=True,
        stderr=subprocess.DEVNULL,
    )


RE_DIE = re.compile(
    r"^\s*<(\d+)><([0-9a-f]+)>:\s+Abbrev Number: \d+ \((DW_TAG_\w+)\)"
)
RE_ATTR = re.compile(r"^\s*<[0-9a-f]+>\s+(DW_AT_\w+)\s*:\s*(.*)$")


def normalize_source_path(path: str) -> str:
    path = path.replace("\\", "/").strip()
    if not path:
        return ""
    marker = "/motorcore/"
    idx = path.lower().find(marker)
    if idx >= 0:
        return path[idx + len(marker) :]
    for sep in ("/FOC/", "/Core/", "/others/", "/Drivers/"):
        j = path.find(sep)
        if j >= 0:
            return path[j + 1 :]
    if path.startswith("/"):
        return Path(path).name
    return path


def parse_dies(text: str) -> Tuple[Dict[int, Die], Dict[int, str]]:
    dies: Dict[int, Die] = {}
    die_source: Dict[int, str] = {}
    stack: List[Die] = []
    cur: Optional[Die] = None
    cu_source = ""

    for line in text.splitlines():
        m_die = RE_DIE.match(line)
        if m_die:
            level = int(m_die.group(1))
            off = int(m_die.group(2), 16)
            tag = m_die.group(3)
            while stack and stack[-1].level >= level:
                stack.pop()
            cur = Die(offset=off, level=level, tag=tag)
            dies[off] = cur
            stack.append(cur)
            die_source[off] = cu_source
            continue
        m_attr = RE_ATTR.match(line)
        if m_attr and cur is not None:
            key = m_attr.group(1)
            val = m_attr.group(2).strip()
            cur.attrs[key] = val
            if cur.tag == "DW_TAG_compile_unit" and key == "DW_AT_name":
                raw = attr_name(val)
                if raw:
                    cu_source = normalize_source_path(raw)
    return dies, die_source


def attr_name(val: str) -> str:
    m = re.search(r":\s*([^:]+)\s*$", val)
    if m:
        return m.group(1).strip()
    return val.strip()


def attr_type_ref(val: str) -> Optional[int]:
    m = re.search(r"<0x([0-9a-f]+)>", val, re.I)
    return int(m.group(1), 16) if m else None


def parse_location_addr(val: str) -> Optional[int]:
    m = re.search(r"DW_OP_addr:\s*([0-9a-f]+)", val, re.I)
    if m:
        return int(m.group(1), 16)
    m = re.search(r"byte block:\s*([0-9a-f ]+)", val, re.I)
    if not m:
        return None
    parts = m.group(1).split()
    if len(parts) >= 5 and parts[0] == "3":
        b = [int(x, 16) for x in parts[1:5]]
        return b[0] | (b[1] << 8) | (b[2] << 16) | (b[3] << 24)
    return None


def parse_member_offset(val: str) -> Optional[int]:
    if val.isdigit() or (val.startswith("-") and val[1:].isdigit()):
        return int(val)
    m = re.search(r"byte block:\s*([0-9a-f ]+)", val, re.I)
    if m:
        parts = m.group(1).split()
        if len(parts) >= 2 and parts[0] == "23":
            b = [int(x, 16) for x in parts[1:]]
            if len(b) >= 4:
                return b[0] | (b[1] << 8) | (b[2] << 16) | (b[3] << 24)
    return None


def build_member_tree(dies: Dict[int, Die], struct_off: int) -> List[Member]:
    struct = dies.get(struct_off)
    if not struct or struct.tag not in ("DW_TAG_structure_type", "DW_TAG_class_type"):
        return []
    members: List[Member] = []
    child_level = struct.level + 1
    for off in sorted(dies.keys()):
        if off <= struct_off:
            continue
        d = dies[off]
        if d.level < child_level:
            break
        if d.level > child_level:
            continue
        if d.tag != "DW_TAG_member":
            continue
        name = attr_name(d.attrs.get("DW_AT_name", ""))
        if not name:
            continue
        loc_s = d.attrs.get("DW_AT_data_member_location", "")
        off_m = parse_member_offset(loc_s)
        if off_m is None:
            continue
        tref = attr_type_ref(d.attrs.get("DW_AT_type", ""))
        if tref is None:
            continue
        members.append(Member(name=name, offset=off_m, type_off=tref))
    return members


_type_cache: Dict[int, TypeInfo] = {}


def resolve_type(dies: Dict[int, Die], off: int, depth: int = 0) -> TypeInfo:
    if off in _type_cache:
        return _type_cache[off]
    if depth > 16:
        return TypeInfo(kind="unknown", size=0)

    d = dies.get(off)
    if not d:
        return TypeInfo(kind="unknown", size=0)

    tag = d.tag
    if tag in ("DW_TAG_typedef", "DW_TAG_const_type", "DW_TAG_volatile_type"):
        tref = attr_type_ref(d.attrs.get("DW_AT_type", ""))
        if tref is not None:
            ti = resolve_type(dies, tref, depth + 1)
            _type_cache[off] = ti
            return ti

    if tag in ("DW_TAG_structure_type", "DW_TAG_class_type"):
        size = int(d.attrs.get("DW_AT_byte_size", "0"))
        members = build_member_tree(dies, off)
        ti = TypeInfo(kind="struct", size=size, members=members)
        _type_cache[off] = ti
        return ti

    if tag == "DW_TAG_array_type":
        tref = attr_type_ref(d.attrs.get("DW_AT_type", ""))
        elem = resolve_type(dies, tref, depth + 1) if tref else TypeInfo(kind="unknown")
        size = int(d.attrs.get("DW_AT_byte_size", "0"))
        ti = TypeInfo(kind="array", size=size, elem_type_off=tref or 0)
        _type_cache[off] = ti
        return ti

    if tag == "DW_TAG_pointer_type":
        ti = TypeInfo(kind="pointer", size=4)
        _type_cache[off] = ti
        return ti

    if tag == "DW_TAG_base_type":
        size = int(d.attrs.get("DW_AT_byte_size", "0"))
        enc = d.attrs.get("DW_AT_encoding", "")
        if "4" in enc or attr_name(d.attrs.get("DW_AT_name", "")) == "float":
            kind = "float"
        elif "7" in enc:
            kind = "uint"
        else:
            kind = "int"
        ti = TypeInfo(kind=kind, size=size)
        _type_cache[off] = ti
        return ti

    if tag == "DW_TAG_enumeration_type":
        size = int(d.attrs.get("DW_AT_byte_size", "4"))
        ti = TypeInfo(kind="int", size=size)
        _type_cache[off] = ti
        return ti

    tref = attr_type_ref(d.attrs.get("DW_AT_type", ""))
    if tref is not None:
        return resolve_type(dies, tref, depth + 1)

    return TypeInfo(kind="unknown", size=0)


def kind_to_tsv(kind: str, size: int) -> str:
    if kind == "float" and size == 4:
        return "float"
    if kind == "uint":
        return "uint"
    return "int"


def collect_globals(
    dies: Dict[int, Die], die_source: Dict[int, str]
) -> List[Tuple[str, int, int, str]]:
    """(name, addr, type_off, source_file) for globals with fixed SRAM address."""
    decl: Dict[int, Tuple[str, int]] = {}
    defs: List[Die] = []

    for off in sorted(dies.keys()):
        d = dies[off]
        if d.tag != "DW_TAG_variable":
            continue
        name = attr_name(d.attrs.get("DW_AT_name", ""))
        tref = attr_type_ref(d.attrs.get("DW_AT_type", ""))
        if d.attrs.get("DW_AT_declaration") == "1" and name and tref is not None:
            decl[off] = (name, tref)
            continue
        if d.attrs.get("DW_AT_location", ""):
            defs.append(d)

    out: List[Tuple[str, int, int, str]] = []
    for d in defs:
        name = attr_name(d.attrs.get("DW_AT_name", ""))
        tref = attr_type_ref(d.attrs.get("DW_AT_type", ""))
        spec = attr_type_ref(d.attrs.get("DW_AT_specification", ""))
        if spec is not None and spec in decl:
            dname, dtref = decl[spec]
            if not name:
                name = dname
            if tref is None:
                tref = dtref
        addr = parse_location_addr(d.attrs.get("DW_AT_location", ""))
        if addr is None or not name or tref is None:
            continue
        if not (RAM_LO <= addr < RAM_HI):
            continue
        src = die_source.get(d.offset, "")
        out.append((name, addr, tref, src))
    return out


def expand_plottable(
    dies: Dict[int, Die],
    path: str,
    base_addr: int,
    type_off: int,
    depth: int,
    source: str,
    out: List[Tuple[str, int, int, str, str]],
    seen: Set[Tuple[str, int]],
) -> None:
    if depth > MAX_STRUCT_DEPTH:
        return
    ti = resolve_type(dies, type_off)
    if ti.kind == "struct":
        for m in ti.members:
            child_path = f"{path}.{m.name}" if path else m.name
            expand_plottable(
                dies,
                child_path,
                base_addr + m.offset,
                m.type_off,
                depth + 1,
                source,
                out,
                seen,
            )
        return
    if ti.kind == "array":
        return
    if ti.kind == "pointer":
        return
    if ti.size not in PLOT_SIZES:
        return
    if ti.kind not in ("float", "int", "uint"):
        if ti.size == 4:
            ti.kind = "float"
        else:
            ti.kind = "int"
    key = (path, base_addr)
    if key in seen:
        return
    seen.add(key)
    out.append((path, base_addr, ti.size, kind_to_tsv(ti.kind, ti.size), source))


def list_dwarf_variables(elf: Path) -> List[Tuple[str, int, int, str, str]]:
    global _type_cache
    _type_cache = {}
    text = run_readelf_info(elf)
    dies, die_source = parse_dies(text)
    rows: List[Tuple[str, int, int, str, str]] = []
    seen: Set[Tuple[str, int]] = set()
    for name, addr, tref, src in collect_globals(dies, die_source):
        expand_plottable(dies, name, addr, tref, 0, src, rows, seen)
    rows.sort(key=lambda r: (r[4].lower(), r[0].lower()))
    return rows


def main() -> int:
    if len(sys.argv) < 2:
        print("usage: elf_dwarf_vars.py <elf>", file=sys.stderr)
        return 1
    elf = Path(sys.argv[1])
    if not elf.is_file():
        print(f"ELF not found: {elf}", file=sys.stderr)
        return 1
    try:
        rows = list_dwarf_variables(elf)
    except (subprocess.CalledProcessError, FileNotFoundError) as e:
        print(f"elf_dwarf_vars: {e}", file=sys.stderr)
        return 1
    if not rows:
        print("elf_dwarf_vars: no plottable variables (need -g2/-g3 in ELF)", file=sys.stderr)
        return 1
    for name, addr, size, kind, src in rows:
        print(f"{name}\t0x{addr:08X}\t{size}\t{kind}\t{src}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
