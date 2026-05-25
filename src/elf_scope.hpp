#pragma once

#include <filesystem>
#include <string>
#include <vector>

#include "scope_channel.hpp"

namespace md {

struct ElfScopeSymbol {
  std::string name;
  std::string source_file;
  std::uint32_t address = 0;
  std::uint32_t size = 0;
  char section = 'B';
  ScopeValueType type = ScopeValueType::Float32;
  bool is_field = false;
};

bool load_elf_scope_symbols(const std::filesystem::path& elf,
                            std::vector<ElfScopeSymbol>& out, std::string& err);

ScopeChannelDef symbol_to_channel(const ElfScopeSymbol& sym);

}  // namespace md
