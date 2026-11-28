#include "flash_script.hpp"
#include "platform.hpp"

#include "project.hpp"

#include <fstream>

namespace md {

namespace {

bool is_intel_hex_or_srec(const std::filesystem::path& p) {
  const auto ext = p.extension().string();
  return ext == ".hex" || ext == ".HEX" || ext == ".s19" || ext == ".S19" ||
         ext == ".mot" || ext == ".MOT";
}

std::filesystem::path rel_to_repo(const std::filesystem::path& repo_root,
                                   const std::filesystem::path& p) {
  if (p.is_relative()) {
    return p;
  }
  std::error_code ec;
  const auto rel = std::filesystem::relative(p, repo_root, ec);
  if (!ec) {
    return rel;
  }
  return p;
}

}  // namespace

bool write_flash_script(const Project& proj, const std::filesystem::path& repo_root,
                        const std::filesystem::path& out_script, std::string& err) {
  if (proj.hex.empty()) {
    err = "还没有选择固件文件：请在上面的「固件 HEX」一行点「浏览」选择 .hex/.bin/.elf";
    return false;
  }
  const auto hex_abs = resolve_project_path(repo_root, proj.hex);
  if (!std::filesystem::exists(hex_abs)) {
    err = "固件文件不存在: " + display_path(hex_abs);
    if (proj.hex != hex_abs) {
      err += "（工程里记的是 " + display_path(proj.hex) + "）";
    }
    return false;
  }

  const auto hex_rel = rel_to_repo(repo_root, hex_abs);
  std::ofstream out(out_script);
  if (!out) {
    err = "无法写入烧录脚本: " + display_path(out_script);
    return false;
  }

  out << "si 1\n";
  out << "speed " << proj.speed_khz << "\n";
  out << "device " << proj.device << "\n";
  out << "connect\n";
  out << "halt\n";
  if (proj.flash_erase) {
    out << "erase\n";
  }
  out << "loadfile " << hex_rel.string() << "\n";
  // loadfile already verifies for Intel HEX/S-record. verifybin treats the file as
  // raw binary (first byte ':') and always fails on .hex.
  if (proj.flash_verify && !is_intel_hex_or_srec(hex_abs)) {
    out << "verifybin " << hex_rel.string() << ", 0x08000000\n";
  }
  if (proj.flash_run) {
    out << "r\n";
    out << "g\n";
  }
  out << "exit\n";
  return true;
}

}  // namespace md
