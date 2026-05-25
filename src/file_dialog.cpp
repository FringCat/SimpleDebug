#include "file_dialog.hpp"

#include <array>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>

#if defined(__linux__)
#include <sys/wait.h>
#endif

namespace md {

namespace {

std::string shell_quote(const std::string& s) {
  std::string out = "'";
  for (char c : s) {
    if (c == '\'') {
      out += "'\\''";
    } else {
      out += c;
    }
  }
  out += "'";
  return out;
}

std::string display_env_prefix() {
  std::ostringstream oss;
#if defined(__linux__)
  oss << "GTK_USE_PORTAL=1 ";
#endif
  if (const char* d = std::getenv("DISPLAY")) {
    oss << "DISPLAY=" << shell_quote(d) << " ";
  } else if (std::getenv("WAYLAND_DISPLAY")) {
    oss << "DISPLAY=:0 ";
  }
  if (const char* w = std::getenv("WAYLAND_DISPLAY")) {
    oss << "WAYLAND_DISPLAY=" << shell_quote(w) << " ";
  }
  return oss.str();
}

int pclose_exit_code(int status) {
#if defined(__linux__)
  if (WIFEXITED(status)) {
    return WEXITSTATUS(status);
  }
#endif
  (void)status;
  return -1;
}

std::string read_stderr_file(const std::filesystem::path& path) {
  std::ifstream in(path);
  if (!in) {
    return {};
  }
  std::ostringstream oss;
  oss << in.rdbuf();
  std::string s = oss.str();
  while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) {
    s.pop_back();
  }
  std::error_code ec;
  std::filesystem::remove(path, ec);
  return s;
}

bool looks_like_display_error(const std::string& stderr_text) {
  return stderr_text.find("display") != std::string::npos ||
         stderr_text.find("Display") != std::string::npos ||
         stderr_text.find("cannot open") != std::string::npos;
}

FilePickResult run_shell_picker(const std::string& inner_cmd, std::filesystem::path& out,
                                std::string& err) {
  const auto stderr_path =
      std::filesystem::temp_directory_path() / "simple_debug_file_dialog.err";
  std::error_code ec;
  std::filesystem::remove(stderr_path, ec);

  const std::string cmd = display_env_prefix() + inner_cmd + " 2>" +
                          shell_quote(stderr_path.string());
  FILE* pipe = popen(cmd.c_str(), "r");
  if (!pipe) {
    err = "popen failed";
    return FilePickResult::Failed;
  }

  std::array<char, 8192> buf{};
  char* line = fgets(buf.data(), static_cast<int>(buf.size()), pipe);
  const int status = pclose(pipe);
  const int code = pclose_exit_code(status);
  const std::string stderr_text = read_stderr_file(stderr_path);

  if (code == 1) {
    if (!stderr_text.empty() && looks_like_display_error(stderr_text)) {
      err = stderr_text + " — run SimpleDebug from a graphical desktop session";
      return FilePickResult::Failed;
    }
    if (!stderr_text.empty() && stderr_text.find("zenity") == std::string::npos) {
      err = stderr_text;
      return FilePickResult::Failed;
    }
    return FilePickResult::Cancelled;
  }
  if (code != 0 && code != -1) {
    err = stderr_text.empty()
              ? "file dialog exit " + std::to_string(code) +
                    " (try: sudo apt install zenity)"
              : stderr_text;
    return FilePickResult::Failed;
  }
  if (line == nullptr) {
    if (!stderr_text.empty()) {
      err = stderr_text;
      return FilePickResult::Failed;
    }
    if (code == -1) {
      err = "file dialog failed (install zenity: sudo apt install zenity)";
      return FilePickResult::Failed;
    }
    return FilePickResult::Cancelled;
  }

  std::string path = buf.data();
  while (!path.empty() && (path.back() == '\n' || path.back() == '\r')) {
    path.pop_back();
  }
  if (path.empty()) {
    return FilePickResult::Cancelled;
  }
  if (!std::filesystem::exists(path)) {
    err = "file not found: " + path;
    return FilePickResult::Failed;
  }
  out = path;
  return FilePickResult::Selected;
}

#if defined(__linux__)
FilePickResult pick_with_zenity(const char* title, const char* filter_desc,
                                const char* pattern,
                                const std::filesystem::path& start_dir,
                                std::filesystem::path& out, std::string& err) {
  const std::string filter = std::string(filter_desc) + " | " + pattern;

  auto run = [&](bool use_filter) -> FilePickResult {
    std::ostringstream cmd;
    cmd << "zenity --file-selection --title=" << shell_quote(title);
    if (!start_dir.empty()) {
      std::string hint = start_dir.string();
      if (std::filesystem::is_directory(start_dir)) {
        hint += "/";
      }
      cmd << " --filename=" << shell_quote(hint);
    }
    if (use_filter) {
      cmd << " --file-filter=" << shell_quote(filter);
    }
    return run_shell_picker(cmd.str(), out, err);
  };

  FilePickResult r = run(true);
  if (r == FilePickResult::Selected || r == FilePickResult::Cancelled) {
    return r;
  }
  return run(false);
}

FilePickResult pick_with_kdialog(const char* title, const char* pattern,
                                 std::filesystem::path& out, std::string& err) {
  std::ostringstream cmd;
  cmd << "kdialog --getopenfilename . "
      << shell_quote(std::string(title) + " (" + pattern + ")");
  return run_shell_picker(cmd.str(), out, err);
}
#endif

FilePickResult pick_file(const char* title, const char* filter_desc, const char* pattern,
                         const std::filesystem::path& start_dir,
                         std::filesystem::path& out, std::string& err) {
#if defined(__linux__)
  FilePickResult r = pick_with_zenity(title, filter_desc, pattern, start_dir, out, err);
  if (r != FilePickResult::Failed) {
    return r;
  }
  return pick_with_kdialog(title, pattern, out, err);
#elif defined(__APPLE__)
  std::ostringstream script;
  script << "POSIX path of (choose file with prompt \"" << title << "\")";
  std::ostringstream cmd;
  cmd << "osascript -e " << shell_quote(script.str());
  (void)filter_desc;
  (void)pattern;
  (void)start_dir;
  return run_shell_picker(cmd.str(), out, err);
#else
  (void)title;
  (void)filter_desc;
  (void)pattern;
  (void)start_dir;
  err = "unsupported platform";
  return FilePickResult::Failed;
#endif
}

std::filesystem::path default_hex_dir(const std::filesystem::path& repo) {
  const auto d = repo / "build/Release";
  if (std::filesystem::is_directory(d)) {
    return d;
  }
  return repo;
}

}  // namespace

FilePickResult pick_hex_file(std::filesystem::path& out, std::string& err,
                             const std::filesystem::path& repo_root) {
  return pick_file("Select HEX file", "HEX files", "*.hex", default_hex_dir(repo_root),
                   out, err);
}

FilePickResult pick_elf_file(std::filesystem::path& out, std::string& err,
                             const std::filesystem::path& repo_root) {
  return pick_file("Select ELF file", "ELF files", "*.elf", default_hex_dir(repo_root),
                   out, err);
}

std::string path_for_project(const std::filesystem::path& path,
                             const std::filesystem::path& repo_root) {
  if (path.empty()) {
    return {};
  }
  std::error_code ec;
  const auto canonical = std::filesystem::weakly_canonical(path, ec);
  const auto base = ec ? path : canonical;
  const auto rel = std::filesystem::relative(base, repo_root, ec);
  if (!ec && !rel.empty() && rel.string()[0] != '.') {
    return rel.string();
  }
  return base.string();
}

}  // namespace md
