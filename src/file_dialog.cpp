#include "file_dialog.hpp"

#include "platform.hpp"

#include <array>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <sstream>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <commdlg.h>
#endif

#if defined(__linux__)
#include <sys/wait.h>
#endif

namespace md {

namespace {

// 以下 shell 相关工具只在 POSIX 分支使用；Windows 用 Win32 对话框，不引 popen。
#if !defined(_WIN32)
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
#endif  // !_WIN32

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

#if defined(_WIN32)

std::wstring widen_utf8(const std::string& s) {
  if (s.empty()) return std::wstring();
  const int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()),
                                    nullptr, 0);
  if (n <= 0) return std::wstring();
  std::wstring w(static_cast<std::size_t>(n), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), &w[0], n);
  return w;
}

// Windows 原生"打开文件"对话框。返回 Selected/Cancelled/Failed，语义与 Linux 分支一致。
FilePickResult pick_with_win32(const char* title, const char* filter_desc,
                               const char* pattern, const std::filesystem::path& start_dir,
                               std::filesystem::path& out, std::string& err) {
  // 过滤器是双 NUL 结尾的宽字符串："描述\0模式\0描述\0模式\0\0"
  std::wstring filter = widen_utf8(std::string(filter_desc) + " (" + pattern + ")");
  filter.push_back(L'\0');
  filter += widen_utf8(pattern);
  filter.push_back(L'\0');
  filter += L"所有文件 (*.*)";
  filter.push_back(L'\0');
  filter += L"*.*";
  filter.push_back(L'\0');
  filter.push_back(L'\0');

  // 起始位置的处理必须小心：把"目录"塞进 lpstrFile 会让对话框把最后一级当文件名，
  // 目录名带尾反斜杠（相对路径、`--root D:\foo\` 都很常见）就直接
  // FNERR_INVALIDFILENAME(0x3002)，而且什么都不弹。
  // 正确做法：目录走 lpstrInitialDir，lpstrFile 只留给"当前已选文件名"。
  std::wstring initial_dir;
  std::wstring initial_name;
  if (!start_dir.empty()) {
    std::error_code ec;
    std::filesystem::path absolute = std::filesystem::weakly_canonical(start_dir, ec);
    if (ec) absolute = start_dir;
    std::filesystem::path dir = absolute;
    if (!std::filesystem::is_directory(dir, ec)) {
      initial_name = dir.filename().wstring();
      dir = dir.parent_path();
    }
    // 逐级回退到第一个真实存在的目录，避免把不存在/相对路径交给对话框。
    for (int depth = 0; depth < 16 && !dir.empty(); ++depth) {
      if (std::filesystem::is_directory(dir, ec)) break;
      initial_name.clear();
      dir = dir.parent_path();
    }
    if (std::filesystem::is_directory(dir, ec)) initial_dir = dir.wstring();
    // 文件名里如果混进路径分隔符或通配符，丢掉它，别把非法内容递给对话框。
    if (!initial_name.empty() &&
        initial_name.find_first_of(L"\\/:*?\"<>|") != std::wstring::npos) {
      initial_name.clear();
    }
  }

  wchar_t buffer[4096] = {0};
  if (!initial_name.empty()) {
    const std::size_t n = (std::min)(initial_name.size(), static_cast<std::size_t>(4000));
    for (std::size_t i = 0; i < n; ++i) buffer[i] = initial_name[i];
    buffer[n] = L'\0';
  }

  // 注意：lpstrTitle / lpstrDefExt 指向的字符串必须活到 GetOpenFileNameW 返回之后，
  // 所以这里先落到局部变量，绝不能直接传临时对象的 c_str()。
  const std::wstring title_w = widen_utf8(title);
  std::wstring ext = widen_utf8(pattern);
  if (!ext.empty() && ext[0] == L'*' && ext.size() > 1) ext.erase(0, 1);
  if (!ext.empty() && ext[0] == L'.') ext.erase(0, 1);

  OPENFILENAMEW ofn{};
  ofn.lStructSize = sizeof(ofn);
  ofn.hwndOwner = nullptr;
  ofn.lpstrFilter = filter.c_str();
  ofn.lpstrFile = buffer;
  ofn.nMaxFile = static_cast<DWORD>(std::size(buffer));
  ofn.lpstrInitialDir = initial_dir.empty() ? nullptr : initial_dir.c_str();
  ofn.lpstrTitle = title_w.c_str();
  ofn.lpstrDefExt = ext.c_str();
  ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR | OFN_EXPLORER;

  if (!GetOpenFileNameW(&ofn)) {
    const DWORD code = CommDlgExtendedError();
    if (code == 0) {
      return FilePickResult::Cancelled;  // 用户按了取消
    }
    char msg[64];
    std::snprintf(msg, sizeof(msg), "GetOpenFileName failed (CommDlgExtendedError=0x%lX)",
                  static_cast<unsigned long>(code));
    err = msg;
    return FilePickResult::Failed;
  }

  out = std::filesystem::path(buffer);
  if (out.empty()) return FilePickResult::Cancelled;
  std::error_code ec;
  if (!std::filesystem::exists(out, ec)) {
    err = "file not found: " + display_path(out);
    return FilePickResult::Failed;
  }
  return FilePickResult::Selected;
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
#elif defined(_WIN32)
  return pick_with_win32(title, filter_desc, pattern, start_dir, out, err);
#else
  (void)title;
  (void)filter_desc;
  (void)pattern;
  (void)start_dir;
  err = "unsupported platform";
  return FilePickResult::Failed;
#endif
}

std::filesystem::path default_hex_dir(const std::filesystem::path& repo,
                                      const std::filesystem::path& current) {
  std::error_code ec;
  if (!current.empty()) {
    auto dir = current;
    if (!std::filesystem::is_directory(dir, ec)) {
      dir = dir.parent_path();
    }
    if (!dir.empty() && std::filesystem::is_directory(dir, ec)) {
      return dir;
    }
  }
  // 没有现成路径时，从工程目录开始——绝不能落在程序自己的 build\Release 里。
  const auto build = repo / "build";
  if (std::filesystem::is_directory(build, ec)) {
    return build;
  }
  if (std::filesystem::is_directory(repo, ec)) {
    return repo;
  }
  return std::filesystem::current_path(ec);
}

}  // namespace

FilePickResult pick_hex_file(std::filesystem::path& out, std::string& err,
                             const std::filesystem::path& repo_root,
                             const std::filesystem::path& current, const char* title) {
  return pick_file(title != nullptr ? title : "Select HEX file", "HEX files", "*.hex",
                   default_hex_dir(repo_root, current), out, err);
}

FilePickResult pick_elf_file(std::filesystem::path& out, std::string& err,
                             const std::filesystem::path& repo_root,
                             const std::filesystem::path& current, const char* title) {
  return pick_file(title != nullptr ? title : "Select ELF file", "ELF files", "*.elf",
                   default_hex_dir(repo_root, current), out, err);
}

#if defined(_WIN32)
namespace {

bool save_with_win32(std::filesystem::path& out, const char* default_name,
                     const std::filesystem::path& base_dir, const char* title,
                     const char* pattern, const char* ext, const char* filter_desc,
                     std::string& err) {
  std::wstring filter = widen_utf8(std::string(filter_desc) + " (" + pattern + ")");
  filter.push_back(L'\0');
  filter += widen_utf8(pattern);
  filter.push_back(L'\0');
  filter += L"所有文件 (*.*)";
  filter.push_back(L'\0');
  filter += L"*.*";
  filter.push_back(L'\0');
  filter.push_back(L'\0');

  std::wstring initial_dir;
  {
    std::error_code ec;
    auto dir = base_dir;
    for (int depth = 0; depth < 16 && !dir.empty(); ++depth) {
      if (std::filesystem::is_directory(dir, ec)) break;
      dir = dir.parent_path();
    }
    if (std::filesystem::is_directory(dir, ec)) initial_dir = dir.wstring();
  }

  wchar_t buffer[4096] = {0};
  const std::wstring name = widen_utf8(default_name != nullptr ? default_name : "");
  const std::size_t n = (std::min)(name.size(), static_cast<std::size_t>(4000));
  for (std::size_t i = 0; i < n; ++i) buffer[i] = name[i];
  buffer[n] = L'\0';

  const std::wstring title_w = widen_utf8(title != nullptr ? title : "Save");
  const std::wstring ext_w = widen_utf8(ext != nullptr ? ext : "");

  OPENFILENAMEW ofn{};
  ofn.lStructSize = sizeof(ofn);
  ofn.hwndOwner = nullptr;
  ofn.lpstrFilter = filter.c_str();
  ofn.lpstrFile = buffer;
  ofn.nMaxFile = static_cast<DWORD>(std::size(buffer));
  ofn.lpstrInitialDir = initial_dir.empty() ? nullptr : initial_dir.c_str();
  ofn.lpstrTitle = title_w.c_str();
  ofn.lpstrDefExt = ext_w.empty() ? nullptr : ext_w.c_str();
  ofn.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR | OFN_EXPLORER;

  if (!GetSaveFileNameW(&ofn)) {
    const DWORD code = CommDlgExtendedError();
    if (code == 0) {
      return false;  // 用户取消
    }
    char msg[64];
    std::snprintf(msg, sizeof(msg), "GetSaveFileName failed (CommDlgExtendedError=0x%lX)",
                  static_cast<unsigned long>(code));
    err = msg;
    return false;
  }
  out = std::filesystem::path(buffer);
  return !out.empty();
}

}  // namespace
#endif

bool save_text_file_dialog(std::filesystem::path& out, const char* default_name,
                           const std::filesystem::path& base_dir, const char* title,
                           const char* pattern, const char* ext, const char* filter_desc) {
  std::string err;
  (void)err;
#if defined(_WIN32)
  return save_with_win32(out, default_name, base_dir, title, pattern, ext, filter_desc, err);
#elif defined(__linux__)
  std::ostringstream cmd;
  cmd << "zenity --file-selection --save --confirm-overwrite --title="
      << shell_quote(title != nullptr ? title : "Save");
  if (default_name != nullptr) {
    std::string hint = base_dir.empty() ? std::string(default_name)
                                        : (base_dir / default_name).string();
    cmd << " --filename=" << shell_quote(hint);
  }
  if (pattern != nullptr) {
    cmd << " --file-filter=" << shell_quote(std::string(filter_desc != nullptr ? filter_desc
                                                                            : "files") +
                                            " | " + pattern);
  }
  const FilePickResult r = run_shell_picker(cmd.str(), out, err);
  return r == FilePickResult::Selected;
#else
  (void)out;
  (void)default_name;
  (void)base_dir;
  (void)title;
  (void)pattern;
  (void)ext;
  (void)filter_desc;
  return false;
#endif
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
