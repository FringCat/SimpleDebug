#include "project.hpp"

#include <fstream>
#include <sstream>

namespace md {

namespace {

bool parse_bool(const std::string& v, bool& out) {
  if (v == "1" || v == "true" || v == "yes") {
    out = true;
    return true;
  }
  if (v == "0" || v == "false" || v == "no") {
    out = false;
    return true;
  }
  return false;
}

std::string trim(std::string s) {
  while (!s.empty() && (s.back() == '\r' || s.back() == ' ' || s.back() == '\t')) {
    s.pop_back();
  }
  std::size_t i = 0;
  while (i < s.size() && (s[i] == ' ' || s[i] == '\t')) {
    ++i;
  }
  return s.substr(i);
}

}  // namespace

std::filesystem::path resolve_project_path(const std::filesystem::path& repo_root,
                                           const std::filesystem::path& p) {
  if (p.empty()) {
    return p;
  }
  if (p.is_absolute()) {
    return p;
  }
  return repo_root / p;
}

void project_set_defaults(Project& p, const std::filesystem::path& repo_root) {
  p.device = "STM32G474CE";
  p.speed_khz = 4000;
  // hex/elf 故意留空：由 App::init 在 <repo>/build 里自动找最新的固件预填，
  // 找不到就让用户"浏览"。以前这里写死 build/Release/x1.elf，等于把一个
  // 必然不存在的路径塞进输入框，用户以为已经选好了。
  p.hex.clear();
  p.elf.clear();
  p.script = repo_root / "debug/flash.jlink";
  p.flash_erase = true;
  p.flash_verify = true;
  p.flash_run = true;
}

bool load_project(const std::filesystem::path& path, Project& out, std::string& err) {
  std::ifstream in(path);
  if (!in) {
    err = "cannot open project: " + path.string();
    return false;
  }
  Project p = out;
  std::string line;
  while (std::getline(in, line)) {
    line = trim(line);
    if (line.empty() || line[0] == '#') {
      continue;
    }
    const auto eq = line.find('=');
    if (eq == std::string::npos) {
      continue;
    }
    const std::string key = trim(line.substr(0, eq));
    const std::string val = trim(line.substr(eq + 1));
    if (key == "device") {
      p.device = val;
    } else if (key == "speed_khz") {
      // 工程文件可能被手改坏，stoi 会抛 invalid_argument/out_of_range —— 不能让它带走整个进程。
      try {
        p.speed_khz = std::stoi(val);
      } catch (const std::exception&) {
        // 保持原值，忽略这一行。
      }
    } else if (key == "hex") {
      p.hex = val;
    } else if (key == "elf") {
      p.elf = val;
    } else if (key == "script") {
      p.script = val;
    } else if (key == "flash_erase") {
      parse_bool(val, p.flash_erase);
    } else if (key == "flash_verify") {
      parse_bool(val, p.flash_verify);
    } else if (key == "flash_run") {
      parse_bool(val, p.flash_run);
    }
  }
  out = p;
  return true;
}

bool save_project(const std::filesystem::path& path, const Project& proj,
                  std::string& err) {
  std::ofstream out(path);
  if (!out) {
    err = "cannot write project: " + path.string();
    return false;
  }
  out << "# SimpleDebug project\n";
  out << "device=" << proj.device << "\n";
  out << "speed_khz=" << proj.speed_khz << "\n";
  out << "hex=" << proj.hex.string() << "\n";
  out << "elf=" << proj.elf.string() << "\n";
  out << "script=" << proj.script.string() << "\n";
  out << "flash_erase=" << (proj.flash_erase ? "1" : "0") << "\n";
  out << "flash_verify=" << (proj.flash_verify ? "1" : "0") << "\n";
  out << "flash_run=" << (proj.flash_run ? "1" : "0") << "\n";
  return true;
}

std::filesystem::path default_project_path(const std::filesystem::path& repo_root) {
  const auto primary = repo_root / kDefaultProjectFile;
  if (std::filesystem::exists(primary)) {
    return primary;
  }
  const auto legacy = repo_root / "motorcore.motorproj";
  if (std::filesystem::exists(legacy)) {
    return legacy;
  }
  return primary;
}

}  // namespace md
