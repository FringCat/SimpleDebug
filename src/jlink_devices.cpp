#include "jlink_devices.hpp"

#include <array>
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <fstream>

#include "platform.hpp"

namespace md {

namespace {

std::string lower_ascii(std::string s) {
  for (char& c : s) {
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  }
  return s;
}

bool parse_csv_line(const std::string& line, JLinkDeviceEntry& out) {
  if (line.find("Manufacturer") != std::string::npos &&
      line.find("Device") != std::string::npos) {
    return false;
  }
  std::vector<std::string> fields;
  for (std::size_t i = 0; i < line.size();) {
    if (line[i] != '"') {
      ++i;
      continue;
    }
    ++i;
    std::string field;
    while (i < line.size() && line[i] != '"') {
      field += line[i++];
    }
    if (i < line.size()) {
      ++i;
    }
    fields.push_back(field);
  }
  if (fields.size() < 2 || fields[1].empty()) {
    return false;
  }
  out.vendor = fields[0];
  out.name = fields[1];
  out.core = fields.size() >= 3 ? fields[2] : "";
  return true;
}

bool contains_insensitive(const std::string& hay, const std::string& needle_lower) {
  if (needle_lower.empty()) {
    return true;
  }
  return lower_ascii(hay).find(needle_lower) != std::string::npos;
}

}  // namespace

// 器件列表缓存放在应用自己的配置目录，不要往用户工程里写 .cache/：
// 之前落在 <repo>/.cache 下，会污染被调试的固件仓库（还会被 git status 带出来）。
std::filesystem::path JLinkDeviceDatabase::default_cache_path(
    const std::filesystem::path& repo_root) {
  return config_dir(repo_root) / "jlink_devices.txt";
}

bool JLinkDeviceDatabase::load_cache(const std::filesystem::path& path,
                                     std::string& err) {
  std::ifstream in(path);
  if (!in) {
    err = "cannot open device list: " + path.string();
    return false;
  }
  entries_.clear();
  std::string line;
  while (std::getline(in, line)) {
    JLinkDeviceEntry e;
    if (parse_csv_line(line, e)) {
      entries_.push_back(std::move(e));
    }
  }
  if (entries_.empty()) {
    err = "device list empty: " + path.string();
    return false;
  }
  sort_entries();
  set_filter(filter_);
  return true;
}

bool JLinkDeviceDatabase::export_from_jlink(const std::filesystem::path& cache_path,
                                            std::string& err) {
  std::error_code ec;
  std::filesystem::create_directories(cache_path.parent_path(), ec);

  const auto script_path = cache_path.parent_path() / "export_devices.jlink";
  {
    std::ofstream script(script_path);
    if (!script) {
      err = "cannot write: " + script_path.string();
      return false;
    }
    script << "ExitOnError 0\n";
    script << "ExpDevList " << cache_path.string() << "\n";
    script << "exit\n";
  }

  const std::filesystem::path exe = find_jlink_executable();
  if (exe.empty()) {
    err = std::string("找不到 ") + jlink_exe_name() +
          "（Windows 默认在 C:\\Program Files\\SEGGER\\JLink，"
          "Linux 默认在 /opt/SEGGER/JLink）";
    return false;
  }

  std::string run_err;
  const ProcessResult proc = run_process(
      exe.string(), {"-nogui", "1", "-CommanderScript", script_path.string()},
      cache_path.parent_path(), nullptr, run_err);
  if (!proc.started) {
    err = "failed to run " + std::string(jlink_exe_name()) + ": " + run_err;
    return false;
  }
  if (!std::filesystem::exists(cache_path)) {
    err = "JLink ExpDevList failed (exit " + std::to_string(proc.exit_code) + ")";
    return false;
  }
  return load_cache(cache_path, err);
}

void JLinkDeviceDatabase::sort_entries() {
  std::sort(entries_.begin(), entries_.end(),
            [](const JLinkDeviceEntry& a, const JLinkDeviceEntry& b) {
              if (a.vendor != b.vendor) {
                return a.vendor < b.vendor;
              }
              return a.name < b.name;
            });
}

void JLinkDeviceDatabase::set_filter(const std::string& needle) {
  filter_ = needle;
  filtered_.clear();
  const std::string n = lower_ascii(needle);
  filtered_.reserve(entries_.size());
  for (int i = 0; i < static_cast<int>(entries_.size()); ++i) {
    const auto& e = entries_[static_cast<std::size_t>(i)];
    if (contains_insensitive(e.vendor, n) || contains_insensitive(e.name, n) ||
        contains_insensitive(e.core, n)) {
      filtered_.push_back(i);
    }
  }
}

}  // namespace md
