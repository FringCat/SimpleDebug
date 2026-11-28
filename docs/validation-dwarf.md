# ELF 变量提取可靠性验证

`src/dwarf_vars.cpp` 替换了原来靠 `python3 scripts/elf_dwarf_vars.py` 的老路子。
下面是用真实固件做的回归，验证"内置解析器"和"python 参考实现"输出是否一致。

## 测试方法

```bat
:: 1) 编出独立测试工具（不进主构建）
cl /nologo /std:c++17 /O2 /utf-8 /EHsc /I src ^
   /Fe:dwarf_test.exe /Fo:obj\ src\dwarf_vars.cpp src\dwarf_vars_test.cpp

:: 2) 两条路径各跑一遍
dwarf_test.exe  <firmware.elf> > cpp.tsv
python scripts\elf_dwarf_vars.py <firmware.elf> > py.tsv

:: 3) 逐行比对（顺序敏感）
powershell -c "$d=Compare-Object (gc cpp.tsv) (gc py.tsv) -SyncWindow 0; if(!$d){'IDENTICAL'}else{$d.Count}"
```

`python` 版本依赖 PATH 里有 `arm-none-eabi-readelf`；C++ 版本不依赖任何外部工具。

## 结果

| 固件 | ELF 大小 | `.debug_info` | 变量行数 | C++ 版耗时 | python 版耗时 | 差异 |
| --- | --- | --- | --- | --- | --- | --- |
| 本仓库作者的 MD_M1_V1_app (`-O2 -g`, GCC 12.2.1, STM32G474) | 1.1 MB | 370 KB | 687 | 38–48 ms | — | — |
| VESC `60_mk6` (`-O2 -g`, GCC 12.2.1, STM32F405 + ChibiOS 3.0.5) | 4.26 MB | 1.58 MB | **1904** | **702 ms** | 4254 ms | **0（逐行一致）** |

VESC 的 kind 分布：`int` 644 / `float` 702 / `uint` 558，来源文件 69 组（`applications/app.c`、
`ChibiOS_3.0.5/os/hal/ports/STM32/LLD/I2Cv1/i2c_lld.c` 等）。

## 端到端（UI 实际调用的入口）

`md::load_elf_scope_symbols()` = DWARF 路径（结构化成员展开）+ 符号表兜底（无 DWARF 的全局量）去重合并。
用 VESC ELF 跑：

```
ok=1 count=2011 ms=367 groups=69
  [0] I2CD2.addr @0x20001CF0 size=2 type=4 src=ChibiOS_3.0.5/os/hal/ports/STM32/LLD/I2Cv1/i2c_lld.c field=1
```

2011 = DWARF 1904 + 符号表补漏（去重后），UI 里按 `source_file` 分成 69 个分组。

## 覆盖范围与已知空缺

- 已覆盖：DWARF 5（GCC 12 默认）、ELF32、全局量 `DW_OP_addr`、结构体/联合体递归展开（深度上限 12）、
  `DW_AT_specification` 声明回填、typedef/const/volatile 穿透、enum→int。
- 代码里写了但**没有真实样本回归**：DWARF 2/3/4、ELF64、`DW_OP_addr` 之外的 location 表达式
  （`DW_OP_addrx`、`DW_OP_piece`、寄存器基址的局部变量）——局部变量提取是后续 Ozone 对标路线的 P0 前提。
- 只收 RAM 窗口 `0x20000000..0x20100000`、size 1/2/4（或 ≤8 的结构体整体）的符号，这是原有设计，
  不是解析缺陷；换芯片要改 `dwarf_vars.cpp` 里的 `kRamLo/kRamHi`。
