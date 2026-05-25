#include "elf_scope.hpp"

#include <array>
#include <cctype>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace md {

namespace {

ScopeValueType kind_from_string(const std::string& k) {
  if (k == "float") {
    return ScopeValueType::Float32;
  }
  if (k == "uint") {
    return ScopeValueType::Uint32;
  }
  return ScopeValueType::Int32;
}

bool parse_tsv_line(const std::string& line, ElfScopeSymbol& out) {
  if (line.empty() || line[0] == '#') {
    return false;
  }
  std::istringstream iss(line);
  std::string name;
  std::string addr_s;
  std::string size_s;
  std::string kind_s;
  if (!(iss >> name >> addr_s >> size_s >> kind_s)) {
    return false;
  }
  std::string source;
  if (std::getline(iss, source)) {
    while (!source.empty() && (source.front() == ' ' || source.front() == '\t')) {
      source.erase(0, 1);
    }
  }
  if (name.empty() || addr_s.size() < 3) {
    return false;
  }
  out.name = name;
  out.source_file = source.empty() ? "globals" : source;
  out.address = static_cast<std::uint32_t>(std::stoul(addr_s, nullptr, 16));
  out.size = static_cast<std::uint32_t>(std::stoul(size_s, nullptr, 10));
  out.type = kind_from_string(kind_s);
  out.section = 'B';
  out.is_field = (name.find('.') != std::string::npos);
  return out.size > 0 && out.size <= 8;
}

bool load_via_python_script(const std::filesystem::path& elf,
                            std::vector<ElfScopeSymbol>& out, std::string& err) {
  const auto script = std::filesystem::path(__FILE__).parent_path().parent_path() /
                    "scripts/elf_vars.py";
  if (!std::filesystem::exists(script)) {
    err = "missing script: " + script.string();
    return false;
  }
  const std::string cmd =
      "python3 \"" + script.string() + "\" \"" + elf.string() + "\" 2>&1";
  FILE* pipe = popen(cmd.c_str(), "r");
  if (!pipe) {
    err = "failed to run elf_vars.py";
    return false;
  }
  std::array<char, 4096> buf{};
  out.clear();
  while (fgets(buf.data(), static_cast<int>(buf.size()), pipe) != nullptr) {
    std::string line = buf.data();
    while (!line.empty() && (line.back() == '\n' || line.back() == '\r')) {
      line.pop_back();
    }
    ElfScopeSymbol sym;
    if (parse_tsv_line(line, sym)) {
      out.push_back(std::move(sym));
    }
  }
  const int code = pclose(pipe);
  if (out.empty()) {
    err = "elf_vars.py returned no symbols (exit " + std::to_string(code) + ")";
    return false;
  }
  return true;
}

}  // namespace

bool load_elf_scope_symbols(const std::filesystem::path& elf,
                            std::vector<ElfScopeSymbol>& out, std::string& err) {
  if (!std::filesystem::exists(elf)) {
    err = "ELF not found: " + elf.string();
    return false;
  }
  return load_via_python_script(elf, out, err);
}

ScopeChannelDef symbol_to_channel(const ElfScopeSymbol& sym) {
  ScopeChannelDef ch;
  ch.name = sym.name;
  ch.address = sym.address;
  ch.size = static_cast<std::uint8_t>(sym.size > 8 ? 8 : sym.size);
  ch.type = sym.type;
  ch.enabled = true;
  return ch;
}

}  // namespace md
