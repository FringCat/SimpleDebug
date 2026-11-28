#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace md {

struct DwarfVar {
  std::string name;      // 例如 "motor.MotorAlg.Iq" 或 "hadc"
  std::uint32_t address; // 绝对地址
  std::uint32_t size;    // 1、2 或 4
  char kind;             // 'f'=float, 'u'=uint, 'i'=int
  std::string source;    // 归一化源文件路径，如 "FOC/foc_alg.c"，未知则 "globals"
};

// 解析 ELF 的 DWARF，返回可绘制的 SRAM 变量（已展开结构体成员）。
// 失败时返回 false 并写入 err（例如 ELF 无 .debug_info）。
bool load_dwarf_variables(const std::filesystem::path& elf,
                          std::vector<DwarfVar>& out, std::string& err);

}  // namespace md
