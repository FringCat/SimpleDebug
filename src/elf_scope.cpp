#include "elf_scope.hpp"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <fstream>
#include <map>
#include <set>
#include <sstream>

#include "dwarf_vars.hpp"

namespace md {
namespace {

// RAM 窗口：原来只认 0x20000000..0x20100000（F4/G4 的 SRAM），H7 的变量全在
// AXI(0x24000000)/D2(0x30000000)/D3(0x38000000)，会被整体过滤掉 -> 面板报
// "no plot-able RAM symbol found"。这里按家族列出窗口。
struct RamWindow { std::uint32_t lo; std::uint32_t hi; };
constexpr RamWindow kRamWindows[] = {
    {0x20000000u, 0x20100000u},  // F4/G4 SRAM，也是 H7 的 DTCM
    {0x24000000u, 0x24090000u},  // H7 AXI SRAM (512K)
    {0x30000000u, 0x30048000u},  // H7 D2 SRAM (288K)
    {0x38000000u, 0x38010000u},  // H7 D3 SRAM (64K)
};
bool in_ram(std::uint32_t addr) {
  for (const RamWindow& w : kRamWindows) {
    if (addr >= w.lo && addr < w.hi) return true;
  }
  return false;
}



ScopeValueType type_from_dwarf(char kind, std::uint32_t size) {
  if (kind == 'f' && size == 4) return ScopeValueType::Float32;
  if (size == 1) return kind == 'u' ? ScopeValueType::Uint8 : ScopeValueType::Int8;
  if (size == 2) return kind == 'u' ? ScopeValueType::Uint16 : ScopeValueType::Int16;
  return kind == 'u' ? ScopeValueType::Uint32 : ScopeValueType::Int32;
}

// ---------------------------------------------------------------------------
// ELF32 符号表解析（只为了在没有 DWARF 或变量缺少 location 时补一批全局量）。
// ---------------------------------------------------------------------------
struct Elf32Section {
  std::uint32_t name = 0;
  std::uint32_t type = 0;
  std::uint32_t offset = 0;
  std::uint32_t size = 0;
  std::uint32_t link = 0;
  std::uint32_t entsize = 0;
};

std::uint32_t read_u32(const std::vector<std::uint8_t>& data, std::size_t off) {
  if (off + 4 > data.size()) return 0;
  return static_cast<std::uint32_t>(data[off]) |
         (static_cast<std::uint32_t>(data[off + 1]) << 8) |
         (static_cast<std::uint32_t>(data[off + 2]) << 16) |
         (static_cast<std::uint32_t>(data[off + 3]) << 24);
}

std::uint16_t read_u16(const std::vector<std::uint8_t>& data, std::size_t off) {
  if (off + 2 > data.size()) return 0;
  return static_cast<std::uint16_t>(
      static_cast<std::uint16_t>(data[off]) |
      (static_cast<std::uint16_t>(data[off + 1]) << 8));
}

std::string read_cstr(const std::vector<std::uint8_t>& data, std::size_t off,
                      std::size_t limit) {
  if (off >= limit) return {};
  std::string out;
  for (std::size_t i = off; i < limit && data[i] != 0; ++i) {
    out.push_back(static_cast<char>(data[i]));
  }
  return out;
}

bool load_symtab_globals(const std::filesystem::path& elf,
                         std::vector<ElfScopeSymbol>& out) {
  std::ifstream in(elf, std::ios::binary);
  if (!in) return false;
  std::vector<std::uint8_t> data((std::istreambuf_iterator<char>(in)),
                                 std::istreambuf_iterator<char>());
  if (data.size() < 52) return false;
  if (!(data[0] == 0x7F && data[1] == 'E' && data[2] == 'L' && data[3] == 'F')) return false;
  if (data[4] != 1 || data[5] != 1) return false;  // 只支持 ELF32 小端

  const std::uint32_t shoff = read_u32(data, 0x20);
  const std::uint16_t shentsize = read_u16(data, 0x2E);
  const std::uint16_t shnum = read_u16(data, 0x30);
  if (shoff == 0 || shentsize < 40 || shnum == 0) return false;

  std::vector<Elf32Section> sections(shnum);
  for (std::uint16_t i = 0; i < shnum; ++i) {
    const std::size_t base = shoff + static_cast<std::size_t>(i) * shentsize;
    if (base + 36 > data.size()) return false;
    sections[i].name = read_u32(data, base + 0);
    sections[i].type = read_u32(data, base + 4);
    sections[i].offset = read_u32(data, base + 16);
    sections[i].size = read_u32(data, base + 20);
    sections[i].link = read_u32(data, base + 24);
    sections[i].entsize = read_u32(data, base + 36);
  }

  for (const Elf32Section& sec : sections) {
    if (sec.type != 2 /*SHT_SYMTAB*/) continue;
    if (sec.link >= sections.size()) continue;
    const Elf32Section& strtab = sections[sec.link];
    if (strtab.offset + strtab.size > data.size()) continue;
    if (sec.offset + sec.size > data.size()) continue;

    const std::size_t entsize = sec.entsize >= 16 ? sec.entsize : 16;
    for (std::size_t off = sec.offset; off + 16 <= sec.offset + sec.size; off += entsize) {
      const std::uint32_t st_name = read_u32(data, off + 0);
      const std::uint32_t st_value = read_u32(data, off + 4);
      const std::uint32_t st_size = read_u32(data, off + 8);
      const std::uint8_t st_info = data[off + 12];
      const std::uint16_t st_shndx = read_u16(data, off + 14);

      const int type = st_info & 0x0F;  // STT_OBJECT == 1
      if (type != 1) continue;
      if (st_shndx == 0) continue;
      if (st_size == 0 || st_size > 8) continue;
      if (!in_ram(st_value)) continue;

      std::string name = read_cstr(data, strtab.offset + st_name, strtab.offset + strtab.size);
      if (name.empty() || name[0] == '_' || name[0] == '.' || name[0] == '$') continue;

      ElfScopeSymbol sym;
      sym.name = name;
      sym.address = st_value;
      sym.size = st_size;
      sym.section = 'B';
      sym.type = type_from_dwarf('i', st_size);
      sym.source_file = "globals";
      sym.is_field = name.find('.') != std::string::npos;
      out.push_back(std::move(sym));
    }
  }
  return !out.empty();
}

}  // namespace

bool load_elf_scope_symbols(const std::filesystem::path& elf,
                            std::vector<ElfScopeSymbol>& out, std::string& err) {
  out.clear();
  std::error_code ec;
  if (!std::filesystem::is_regular_file(elf, ec)) {
    err = "ELF 文件不存在: " + elf.string();
    return false;
  }

  // 首选 DWARF：只有它能给出结构体成员的地址（motor.MotorAlg.Kp 这类）。
  std::vector<DwarfVar> dwarf_vars;
  std::string dwarf_err;
  const bool have_dwarf = load_dwarf_variables(elf, dwarf_vars, dwarf_err);

  std::set<std::string> seen_names;
  std::set<std::uint32_t> seen_addrs;
  if (have_dwarf) {
    out.reserve(dwarf_vars.size());
    for (const DwarfVar& var : dwarf_vars) {
      if (var.size == 0 || var.size > 8) continue;
      if (!in_ram(var.address)) continue;
      ElfScopeSymbol sym;
      sym.name = var.name;
      sym.address = var.address;
      sym.size = var.size;
      sym.section = 'B';
      sym.type = type_from_dwarf(var.kind, var.size);
      sym.source_file = var.source.empty() ? "globals" : var.source;
      sym.is_field = sym.name.find('.') != std::string::npos;
      seen_names.insert(sym.name);
      seen_addrs.insert(sym.address);
      out.push_back(std::move(sym));
    }
  }

  // 再用静态符号表补漏（无 -g 构建、或局部静态量也能补上）。
  std::vector<ElfScopeSymbol> extra;
  load_symtab_globals(elf, extra);
  for (ElfScopeSymbol& sym : extra) {
    if (seen_names.count(sym.name) != 0) continue;
    if (seen_addrs.count(sym.address) != 0) continue;
    seen_names.insert(sym.name);
    seen_addrs.insert(sym.address);
    out.push_back(std::move(sym));
  }

  if (out.empty()) {
    err = "no plot-able RAM symbol found";
    if (!have_dwarf) err += " (" + dwarf_err + ")";
    return false;
  }

  // 先分组后按名字排序，UI 的变量树按 source_file 分组，顺序稳定才不会乱跳。
  std::sort(out.begin(), out.end(), [](const ElfScopeSymbol& a, const ElfScopeSymbol& b) {
    if (a.source_file != b.source_file) return a.source_file < b.source_file;
    return a.name < b.name;
  });
  err.clear();
  return true;
}

ScopeChannelDef symbol_to_channel(const ElfScopeSymbol& sym) {
  ScopeChannelDef ch;
  ch.name = sym.name;
  ch.address = sym.address;
  // 采样器一次只读 1/2/4 字节；超过 4 的（double、结构体）按 4 截断。
  ch.size = static_cast<std::uint8_t>(sym.size > 4 ? 4 : sym.size);
  ch.type = sym.type;
  ch.enabled = true;
  return ch;
}

}  // namespace md
