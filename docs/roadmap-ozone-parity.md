# SimpleDebug 替代 Ozone：能力差距与开发路线图

> 结论先说：**"调试"这件事 SimpleDebug 目前一件都没做**——它能连接、能采样变量、能 RTT、能烧写，
> 但没有 halt/go/step、没有断点、没有寄存器窗口、没有反汇编。Ozone 的核心价值恰恰全在这一块。
> 所以路线图的重点是"补一个真正的 GDB 级调试内核"，而不是继续堆采样功能。

## 0. 现状盘点（以当前代码为准）

| 能力 | SimpleDebug 现状 | Ozone | 差距等级 |
|---|---|---|---|
| 连接/断开（SWD） | ✅ `JLinkDrv::connect_swd` | ✅ | 持平 |
| 烧写 | ✅ 生成 `.jlink` 脚本调 `JLinkExe` | ✅ 内置 | 体验差（外挂进程） |
| RTT 打印 | ✅ | ✅ | 略差（无过滤/着色/分组） |
| 变量采样波形 | ✅（自家 HSS + DWARF 全局变量） | ✅ 支持 | 略差（只支持全局/静态） |
| ELF 符号解析 | ✅ 内置 DWARF 2–5（不依赖 python） | ✅ | 持平 |
| **停机/运行/单步** | ❌ 完全没有 | ✅ | **致命** |
| **断点（源码/地址/条件）** | ❌ | ✅ | **致命** |
| **寄存器窗口** | ❌ | ✅ | **致命** |
| **反汇编** | ❌ | ✅ | **致命** |
| **调用栈回溯** | ❌ | ✅ | **致命** |
| 变量监视/编辑（运行时） | ❌ | ✅ | 高 |
| 表达式求值（`motor.Kp*2`） | ❌ | ✅ | 高 |
| RTOS 感知（线程列表） | ❌ | ✅ | 中 |
| 指令 trace / 覆盖统计 | ❌ | ⚠️ 需 J-Trace | 低（硬件受限） |
| 脚本自动化 | ❌ | ✅ (C 脚本 + 自动化 socket) | 中 |

**判断**：要"初步替代 Ozone"，P0+P1 必须先做完（halt/step/断点/寄存器/反汇编/调用栈），
否则它在功能上仍然只是一个"高级示波器 + 烧写器"，用户不会拿它替代 Ozone。

## 1. J-Link SDK 提供了什么（能力边界）

`libjlinkarm` / `JLinkARM.dll` 里和调试相关、值得用的符号（**均需用 `jlinkarm.h` 核对签名后再接入**，
当前代码里已经踩过三个"凭印象写签名"的坑：`ExecCommand`、`Connect`、`ReadMem*`）：

- 运行控制：`JLINKARM_Halt` / `JLINKARM_Go` / `JLINKARM_Step` / `JLINKARM_IsHalted` /
  `JLINKARM_WaitForHalt(timeout)` / `JLINKARM_Reset`。
- 断点：`JLINKARM_SetBPEx(addr, type)` / `JLINKARM_ClearBPEx(addr)` / `JLINKARM_SetBP(handle)` 系列。
  Cortex-M3/M4 硬件断点通常只有 4–6 个，必须做"断点池 + 失败回退到软件断点（改 flash 0xCC 不可行 →
  只能在 RAM 里 patch 0xBE00/0xBExx）"的设计。
- 寄存器：`JLINKARM_ReadReg(id)` / `JLINKARM_WriteReg(id, val)` / `JLINKARM_ReadRegs(buf, mask)`；
  `JLINKARM_GetRegisterList()` 拿名称表（比硬编码 R0-R15 可靠）。
- 内存：已有的 `ReadMem/WriteMem` 足够做 hex 视图与 patch。
- 状态：`JLINKARM_GetDebugInfo()`（含 halt 原因、通信延迟）、`JLINKARM_IsConnected()`。
- RTT：已有。
- 注意 **没有**：源码级单步、行号映射、调用栈、表达式——这些全得自己用 ELF/DWARF 实现（下节）。
- 注意 **没有**：SWO/ITM 输出（J-Link 不暴露 SWO 抓包 API，只能靠 RTT 替代），ETM 指令 trace 只有 J-Trace 硬件才有。

## 2. 复用现有资产的判断

现有 DWARF 解析器（`src/dwarf_vars.cpp`，1631 行）已经能吃 `.debug_info` 的 DIE 树，只是只输出"带地址的变量"。
扩展它比换一套库划算：

- 需要新增的 DIE 处理：`DW_TAG_subprogram`（函数名/低高 PC/参数）、`DW_TAG_lexical_block`、
  `DW_AT_decl_line`、`DW_AT_frame_base`。
- 需要新增的段解析：`.debug_line`（地址↔文件行号，DWARF5 的 line program 变长表头要按版本分支）、
  `.debug_frame` 或 `.eh_frame`（CFI，做 stack unwinding）。
- 现有"结构体递归展开"逻辑正好可以复用到"局部变量树"和"指针/结构体展开"上。

替代方案（不推荐）：链接 libdwarf / elfutils —— 许可与体积都变重，且我们已经跨平台手写了一版。

## 3. 路线图（按"能替代 Ozone"的完成度排序）

### P0 — 调试内核（估 4–6 天，做完才能叫调试器）

1. `DebugSession` 状态机：`Disconnected → Attached(halted/running) → Stepping`；所有 J-Link 调用仍走 `JLinkDrv` 的锁。
2. 运行控制按钮 + 快捷键：Go(F5) / Halt(F6) / StepOver(F10) / StepInto(F11) / StepOut(Shift+F11) / Reset(F8)。
   - 单步 over/into 的区分：反汇编层看当前指令是不是 BL/BLX，决定 temp breakpoint 落在 +2/+4。
3. **断点管理器**：地址断点 + 源码行断点；4 个硬件断点用满后明确报错（不要静默失败）。
4. **寄存器面板**：R0–R15、xPSR、MSP/PSP、FPU 寄存器（有 FPU 时）；可编辑并写回。
5. **内存 hex 视图**：地址跳转、ASCII 列、按字/半字/字节切换、32 位写。
6. **反汇编视图**：优先内嵌 Capstone（MIT，可静态链，~1 MB）；若不想引依赖，退到调用
   `arm-none-eabi-objdump -d` 再解析（但实时单步时进程调用开销大，不推荐）。

**验收**：接上任何一块 STM32 板，能 halt 在任意处、看寄存器、单步执行代码、在某地址下断点并命中。

### P1 — 源码级调试（估 5–7 天，Ozone 最强的地方）

1. `.debug_line` 解析 → `addr → (file, line)` 与 `(file, line) → addr` 双向映射（处理宏/inline 的坑：
   inline 函数要按 `DW_AT_call_file/call_line` 回溯到调用点，先做简单版：取最内层）。
2. **源码面板**：打开源文件、当前执行行高亮、行号槽点击下断点、断点红点状态同步。
3. **调用栈面板**：`.debug_frame` CFI unwind，得到 `PC / function / file:line` 列表；FPU/AAPCS 的
   `DW_CFA_*` 要覆盖 R13/R14（至少能处理标准 prologue）。
4. 断点落盘：存进 `.sdebug` 工程文件（现在工程里只有路径和设备，加 `[[breakpoints]]` 段）。

**验收**：能在 `main.c` 某行下断点、命中断点后看到源码行高亮和正确的调用栈（含递归函数）。

### P2 — 变量与表达式（估 6–8 天）

1. 从 DWARF 拿局部变量 + 参数，按 `DW_AT_frame_base`（CFA 相对偏移）定位到栈地址。
2. 表达式解析器（递归下降，支持 `a.b->c[i]`、`+ - * /`、强转、`@0x20000000` 绝对地址），
   求值结果类型化，支持写回。
3. 现有"波形变量选择"复用同一套符号索引 → 采样功能会自动获得"仅全局"之外的能力（当前只支持全局）。
4. 变量窗口：树形展开、hover 看值、编辑、`float` 显示精度、数组切片。

**验收**：在函数内停住，能看到局部变量真实值（不是 `optimized out` 时），能改一个全局 float 并让固件响应。

### P3 — RTOS 感知（估 4–5 天，VESC/ChibiOS 用户会立刻用上）

1. 符号探测：找 `ch.rlist` / `ch_debug`（ChibiOS）或 `pxCurrentTCB`（FreeRTOS），识别 OS 类型。
2. 线程列表：TID/名称/状态/优先级/栈顶寄存器快照；点击切换"当前线程上下文"。
3. 栈水位：按线程栈区扫描 `0xA5A5A5A5` 模式，给出栈使用率（Ozone 有类似能力）。
4. 与 P1 调用栈联动：unwind 到线程入口就停。

**验收**：在 VESC 固件上 halt，能看到 `ch` 里的线程列表和每个线程的栈使用率。

### P4 — 体验与工程化（估 3–4 天）

1. 烧写从"起 `JLinkExe` 子进程"迁回进程内 `JLINKARM_WriteMem` + flash loader（J-Link 有
   `JLINKARM_ExecCommand("loadfile ...")` 也可，但进度回显差）；至少把现有脚本进程的错误解析做好。
2. reset & run to main（Ozone 的 `Reset + Go to main`）—— 依赖 P1 的 `main` 地址。
3. 会话恢复：上次的窗口布局（已有 ini）、上次工程、上次断点。
4. 单元测试：`dwarf_vars_test` 已可用作回归；再加 `.debug_line`/CFI 的 golden 测试（喂真实 ELF 比产物）。

### P5 — 长期可选项（不建议现在做）

- 指令 trace：只在用户买 J-Trace 时有意义，`JLINKARM_EnableTrace` 系列。
- 功耗/时序分析：需要额外硬件，放弃。
- 脚本引擎：先做 `--batch "halt; regs; mem 0x20000000 64"` 这种 CLI 自动化，比内嵌脚本语言性价比高。

## 4. 架构改动建议（避免 P1 之后代码继续膨胀）

`app.cpp` 已经 2200 行，再塞调试器会失控。建议在动手 P0 之前先切一刀：

```
src/
  app.cpp              # 只留编排、菜单、面板容器（目标 < 800 行）
  debug/
    debug_session.{hpp,cpp}   # 状态机、Run/Halt/Step、断点池
    registers.{hpp,cpp}       # 寄存器读写与显示名
    disasm.{hpp,cpp}          # Capstone 封装 / objdump 回退
    stack_unwind.{hpp,cpp}    # CFI
  elf/
    dwarf_vars.cpp            # 现有（变量）
    dwarf_funcs.cpp           # 新增：subprogram / .debug_line
  ui/
    panel_registers.cpp  panel_disasm.cpp  panel_source.cpp  panel_callstack.cpp  panel_memory.cpp
```

关键约束（沿用现有约定，别破坏）：
- 所有 J-Link 调用只能在**一个线程**上做，UI 线程通过队列投递命令（现在 monitor 线程已经这样做了，
  `HssReader` 的通道配置就是模板）。
- 新增的 ELF 解析必须能优雅失败（`dwarf_vars` 已经做到：坏 ELF 只返回 false + 明确错误，不崩）。
- 面板一律遵守"`ImGui::Begin` 必须配对 `End`"的约定（现有 `begin_panel` 已经修好）。

## 5. 里程碑与"能替代 Ozone"的判据

| 里程碑 | 内容 | 判据 |
|---|---|---|
| M1 | P0 完成 | 能 halt/step/看寄存器/下断点/反汇编 |
| M2 | P1 完成 | 能在源码行下断点、命中后看源码高亮 + 调用栈 |
| M3 | P2 完成 | 能看/改局部与全局变量，能写表达式 |
| M4 | P3 完成 | 能列出 RTOS 线程与栈使用率 |

**只有到 M2 才建议对外说"能初步替代 Ozone"**；M1 之前仍然只是"比 RTT Viewer 强一点的采样工具"。

## 6. 风险清单

1. **硬件断点只有 4 个**（M3/M4）——这是硬限制，必须给用户明确反馈，否则会被当成 bug。
2. **没有 SWO**：想抓 `printf` 只能用 RTT（需要固件配合），这点要写进文档，别让用户以为是缺陷。
3. **CFI unwind 是最大不确定性**：GCC `-O2` 生成的 CFA 程序可能很刁钻，先做"能跑到线程入口即可"，
   不要一开始就追求 100% 准确。
4. **调试与烧写争用 J-Link**：同一时刻只能有一个会话，需要互斥（flash 时禁止 attach）。
5. **Capstone 引入体积**：静态链会 +1 MB；如果坚持零依赖，就只能走 objdump 子进程，实时性差一个数量级。
