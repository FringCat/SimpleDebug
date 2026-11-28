#include "platform.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <thread>

#if defined(_WIN32)
#if !defined(NOMINMAX)
#define NOMINMAX
#endif
#if !defined(WIN32_LEAN_AND_MEAN)
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <winver.h>
#else
#include <cerrno>
#include <climits>
#include <cstdlib>
#include <dlfcn.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace md {
namespace {

std::string g_program_path;  // argv[0]，惰性使用

// 把一行原始字节转成 UTF-8：能通过 UTF-8 校验就原样返回，否则按 ANSI 代码页转换。
std::string line_to_utf8(const std::string& raw) {
#if defined(_WIN32)
  bool valid = true;
  int expect = 0;
  for (unsigned char c : raw) {
    if (expect > 0) {
      if ((c & 0xC0) != 0x80) {
        valid = false;
        break;
      }
      --expect;
    } else if (c >= 0x80) {
      if ((c & 0xE0) == 0xC0) {
        expect = 1;
      } else if ((c & 0xF0) == 0xE0) {
        expect = 2;
      } else if ((c & 0xF8) == 0xF0) {
        expect = 3;
      } else {
        valid = false;
        break;
      }
    }
  }
  if (valid) return raw;
  int n = MultiByteToWideChar(CP_ACP, 0, raw.c_str(), static_cast<int>(raw.size()),
                              nullptr, 0);
  if (n <= 0) return raw;
  std::wstring wide(static_cast<std::size_t>(n), L'\0');
  MultiByteToWideChar(CP_ACP, 0, raw.c_str(), static_cast<int>(raw.size()), &wide[0], n);
  int m = WideCharToMultiByte(CP_UTF8, 0, wide.c_str(), n, nullptr, 0, nullptr, nullptr);
  if (m <= 0) return raw;
  std::string out(static_cast<std::size_t>(m), '\0');
  WideCharToMultiByte(CP_UTF8, 0, wide.c_str(), n, &out[0], m, nullptr, nullptr);
  return out;
#else
  return raw;
#endif
}

// 按行切分：保留完整行回调，返回不完整的尾巴。
void feed_lines(std::string& pending, const char* data, std::size_t len,
                const std::function<void(const std::string&)>& on_line,
                std::string& all) {
  pending.append(data, len);
  std::size_t pos = 0;
  while (true) {
    std::size_t nl = pending.find('\n', pos);
    if (nl == std::string::npos) break;
    std::string line = pending.substr(pos, nl - pos);
    if (!line.empty() && line.back() == '\r') line.pop_back();
    std::string utf8 = line_to_utf8(line);
    all += utf8;
    all += '\n';
    if (on_line) on_line(utf8);
    pos = nl + 1;
  }
  pending.erase(0, pos);
}

void flush_tail(std::string& pending,
                const std::function<void(const std::string&)>& on_line,
                std::string& all) {
  if (pending.empty()) return;
  std::string line = pending;
  if (!line.empty() && line.back() == '\r') line.pop_back();
  std::string utf8 = line_to_utf8(line);
  all += utf8;
  all += '\n';
  if (on_line) on_line(utf8);
  pending.clear();
}

#if defined(_WIN32)

std::wstring widen(const std::string& s) {
  if (s.empty()) return std::wstring();
  int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), nullptr, 0);
  if (n <= 0) n = MultiByteToWideChar(CP_ACP, 0, s.c_str(), static_cast<int>(s.size()),
                                      nullptr, 0);
  if (n <= 0) return std::wstring();
  std::wstring w(static_cast<std::size_t>(n), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), &w[0], n);
  return w;
}

std::string narrow(const std::wstring& w) {
  if (w.empty()) return std::string();
  int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), nullptr, 0,
                              nullptr, nullptr);
  if (n <= 0) return std::string();
  std::string s(static_cast<std::size_t>(n), '\0');
  WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), &s[0], n, nullptr,
                      nullptr);
  return s;
}

// MSVCRT 的命令行转义规则：反斜杠只在引号前加倍。
std::wstring quote_arg(const std::wstring& arg) {
  if (!arg.empty() && arg.find_first_of(L" \t\n\v\"") == std::wstring::npos) return arg;
  std::wstring out;
  out.push_back(L'"');
  std::size_t backslashes = 0;
  for (wchar_t c : arg) {
    if (c == L'\\') {
      ++backslashes;
    } else if (c == L'"') {
      out.append(backslashes * 2 + 1, L'\\');
      out.push_back(L'"');
      backslashes = 0;
    } else {
      out.append(backslashes, L'\\');
      backslashes = 0;
      out.push_back(c);
    }
  }
  out.append(backslashes * 2, L'\\');
  out.push_back(L'"');
  return out;
}

std::wstring search_on_path(const std::wstring& name) {
  wchar_t buf[4096];
  DWORD n = SearchPathW(nullptr, name.c_str(), nullptr, static_cast<DWORD>(4096), buf,
                        nullptr);
  if (n == 0 || n >= 4096) {
    n = SearchPathW(nullptr, name.c_str(), L".exe", static_cast<DWORD>(4096), buf, nullptr);
  }
  if (n == 0 || n >= 4096) return std::wstring();
  return buf;
}

std::wstring ascii_lower(std::wstring s) {
  for (wchar_t& c : s) {
    if (c >= L'A' && c <= L'Z') c = static_cast<wchar_t>(c - L'A' + L'a');
  }
  return s;
}

bool contains_ci(const std::wstring& haystack, const wchar_t* needle) {
  return ascii_lower(haystack).find(ascii_lower(needle)) != std::wstring::npos;
}

// PATH 上可能躺着同名的别家程序 —— Oracle JDK 就带一个 jlink.exe（Java 链接器），
// SearchPathW 大小写不敏感会直接命中它，然后启动失败/更糟：跑去启动一个完全不相干的程序。
// 所以对"不在 SEGGER 目录里"的候选，必须靠文件版本信息里的描述做身份校验。
bool identity_says_segger(const std::filesystem::path& p, const wchar_t* field) {
  DWORD dummy = 0;
  const DWORD size = GetFileVersionInfoSizeW(p.c_str(), &dummy);
  if (size == 0) return false;
  std::vector<unsigned char> buf(size);
  if (!GetFileVersionInfoW(p.c_str(), 0, size, buf.data())) return false;

  struct LangCodePage {
    WORD lang;
    WORD code_page;
  };
  LangCodePage* translations = nullptr;
  UINT trans_len = 0;
  if (!VerQueryValueW(buf.data(), L"\\VarFileInfo\\Translation",
                      reinterpret_cast<void**>(&translations), &trans_len) ||
      translations == nullptr || trans_len < sizeof(LangCodePage)) {
    return false;
  }
  for (UINT i = 0; i + sizeof(LangCodePage) <= trans_len; ++i) {
    wchar_t key[128];
    std::swprintf(key, 128, L"\\StringFileInfo\\%04x%04x\\%s",
                  static_cast<unsigned>(translations[i].lang),
                  static_cast<unsigned>(translations[i].code_page), field);
    wchar_t* value = nullptr;
    UINT value_len = 0;
    if (!VerQueryValueW(buf.data(), key, reinterpret_cast<void**>(&value), &value_len) ||
        value == nullptr || value_len == 0) {
      continue;
    }
    const std::wstring text(value, value_len);
    if (contains_ci(text, L"j-link") || contains_ci(text, L"segger")) return true;
  }
  return false;
}

// 候选路径的任意上级目录名里出现 segger —— 说明它确实来自 SEGGER 的安装目录。
bool under_segger_dir(const std::filesystem::path& p) {
  std::filesystem::path dir = p.parent_path();
  for (int depth = 0; depth < 4 && !dir.empty(); ++depth) {
    if (contains_ci(dir.filename().wstring(), L"segger") ||
        contains_ci(dir.filename().wstring(), L"jlink")) {
      return true;
    }
    dir = dir.parent_path();
  }
  return false;
}

bool looks_like_segger_jlink(const std::filesystem::path& p) {
  if (under_segger_dir(p)) return true;
  return identity_says_segger(p, L"FileDescription") ||
         identity_says_segger(p, L"ProductName");
}

std::vector<std::filesystem::path> segger_dirs() {
  std::vector<std::filesystem::path> dirs;
  const wchar_t* envs[] = {L"ProgramFiles", L"ProgramFiles(x86)", L"ProgramW6432"};
  for (const wchar_t* env : envs) {
    DWORD n = GetEnvironmentVariableW(env, nullptr, 0);
    if (n == 0) continue;
    std::wstring base(static_cast<std::size_t>(n), L'\0');
    GetEnvironmentVariableW(env, &base[0], n);
    if (!base.empty() && base.back() == L'\0') base.pop_back();
    std::filesystem::path segger(base);
    segger /= L"SEGGER";
    std::error_code ec;
    if (!std::filesystem::is_directory(segger, ec)) continue;
    for (auto it = std::filesystem::directory_iterator(segger, ec);
         !ec && it != std::filesystem::directory_iterator(); it.increment(ec)) {
      if (it->is_directory()) dirs.push_back(it->path());
    }
  }
  // 兜底：显式写死的常见安装位置。
  dirs.emplace_back(L"C:\\Program Files\\SEGGER\\JLink");
  dirs.emplace_back(L"C:\\Program Files (x86)\\SEGGER\\JLink");
  return dirs;
}

#endif  // _WIN32

}  // namespace

void set_program_path(const char* argv0) {
  if (argv0 != nullptr && argv0[0] != '\0') g_program_path = argv0;
}

std::filesystem::path program_dir() {
#if defined(_WIN32)
  wchar_t buf[4096];
  DWORD n = GetModuleFileNameW(nullptr, buf, static_cast<DWORD>(4096));
  if (n > 0 && n < 4096) {
    std::filesystem::path p(buf);
    return p.parent_path();
  }
#elif defined(__linux__)
  std::error_code ec;
  std::filesystem::path exe = std::filesystem::read_symlink("/proc/self/exe", ec);
  if (!ec && !exe.empty()) return exe.parent_path();
#endif
  if (!g_program_path.empty()) {
    std::error_code ec;
    std::filesystem::path p = std::filesystem::weakly_canonical(g_program_path, ec);
    if (!ec && !p.empty()) return p.parent_path();
  }
  std::error_code ec;
  return std::filesystem::current_path(ec);
}

std::filesystem::path config_dir(const std::filesystem::path& repo_root) {
  std::error_code ec;
  std::filesystem::path local = repo_root / "tool";
  if (!repo_root.empty() && std::filesystem::is_directory(local, ec)) {
    std::filesystem::path probe = local / ".write_probe";
    std::ofstream test(probe, std::ios::out | std::ios::trunc);
    if (test.good()) {
      test.close();
      std::filesystem::remove(probe, ec);
      return local;
    }
  }
#if defined(_WIN32)
  wchar_t buf[1024];
  DWORD n = GetEnvironmentVariableW(L"APPDATA", buf, 1024);
  std::filesystem::path base = (n > 0 && n < 1024) ? std::filesystem::path(buf)
                                                   : std::filesystem::path(".");
  std::filesystem::path dir = base / "SimpleDebug";
#elif defined(__APPLE__)
  const char* home = std::getenv("HOME");
  std::filesystem::path dir =
      std::filesystem::path(home != nullptr ? home : ".") / "Library/Application Support/SimpleDebug";
#else
  const char* xdg = std::getenv("XDG_CONFIG_HOME");
  const char* home = std::getenv("HOME");
  std::filesystem::path base = (xdg != nullptr && xdg[0] != '\0')
                                   ? std::filesystem::path(xdg)
                                   : std::filesystem::path(home != nullptr ? home : ".") / ".config";
  std::filesystem::path dir = base / "SimpleDebug";
#endif
  std::filesystem::create_directories(dir, ec);
  return dir;
}

// ---------------------------------------------------------------------------
// DynamicLibrary
// ---------------------------------------------------------------------------
bool DynamicLibrary::load(const std::vector<std::filesystem::path>& candidates,
                          std::string& err) {
  close();
  err.clear();
  for (const std::filesystem::path& candidate : candidates) {
    if (candidate.empty()) continue;
#if defined(_WIN32)
    HMODULE handle = LoadLibraryW(candidate.wstring().c_str());
    if (handle != nullptr) {
      handle_ = reinterpret_cast<void*>(handle);
#else
    void* handle = dlopen(candidate.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (handle != nullptr) {
      handle_ = handle;
#endif
      path_ = candidate;
      err.clear();
      return true;
    }
#if defined(_WIN32)
    err += "\n  " + candidate.string() + ": windows error " +
           std::to_string(static_cast<long long>(GetLastError()));
#else
    const char* reason = dlerror();
    err += "\n  " + candidate.string() + ": " + (reason != nullptr ? reason : "unknown");
#endif
  }
  if (err.empty()) err = "no library candidate was provided";
  err = "failed to load jlinkarm library:" + err;
  return false;
}

void DynamicLibrary::close() {
  if (handle_ == nullptr) return;
#if defined(_WIN32)
  FreeLibrary(reinterpret_cast<HMODULE>(handle_));
#else
  dlclose(handle_);
#endif
  handle_ = nullptr;
  path_.clear();
}

void* DynamicLibrary::symbol(const char* name) const {
  if (handle_ == nullptr || name == nullptr) return nullptr;
#if defined(_WIN32)
  return reinterpret_cast<void*>(
      GetProcAddress(reinterpret_cast<HMODULE>(handle_), name));
#else
  return dlsym(handle_, name);
#endif
}

// ---------------------------------------------------------------------------
// 子进程
// ---------------------------------------------------------------------------
#if defined(_WIN32)

ProcessResult run_process(const std::string& program, const std::vector<std::string>& args,
                          const std::filesystem::path& cwd,
                          const std::function<void(const std::string&)>& on_line,
                          std::string& err) {
  ProcessResult result;
  std::wstring exe = widen(program);
  std::filesystem::path full;
  if (exe.find(L'\\') == std::wstring::npos && exe.find(L'/') == std::wstring::npos) {
    std::wstring found = search_on_path(exe);
    if (!found.empty()) full = found;
  }
  if (full.empty()) full = std::filesystem::path(exe);

  std::wstring cmdline = quote_arg(full.wstring());
  for (const std::string& arg : args) {
    cmdline.push_back(L' ');
    cmdline += quote_arg(widen(arg));
  }

  SECURITY_ATTRIBUTES sa{};
  sa.nLength = sizeof(sa);
  sa.bInheritHandle = TRUE;
  HANDLE read_pipe = nullptr;
  HANDLE write_pipe = nullptr;
  if (!CreatePipe(&read_pipe, &write_pipe, &sa, 0)) {
    err = "CreatePipe failed: " + std::to_string(static_cast<long long>(GetLastError()));
    return result;
  }
  SetHandleInformation(read_pipe, HANDLE_FLAG_INHERIT, 0);

  HANDLE nul = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa,
                           OPEN_EXISTING, 0, nullptr);

  STARTUPINFOW si{};
  si.cb = sizeof(si);
  si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
  si.wShowWindow = SW_HIDE;
  si.hStdOutput = write_pipe;
  si.hStdError = write_pipe;
  si.hStdInput = (nul != INVALID_HANDLE_VALUE) ? nul : GetStdHandle(STD_INPUT_HANDLE);

  PROCESS_INFORMATION pi{};
  std::wstring cwd_w = cwd.empty() ? std::wstring() : cwd.wstring();
  std::vector<wchar_t> mutable_cmd(cmdline.begin(), cmdline.end());
  mutable_cmd.push_back(L'\0');
  BOOL ok = CreateProcessW(nullptr, mutable_cmd.data(), nullptr, nullptr, TRUE,
                           CREATE_NO_WINDOW, nullptr,
                           cwd_w.empty() ? nullptr : cwd_w.c_str(), &si, &pi);
  CloseHandle(write_pipe);
  if (nul != INVALID_HANDLE_VALUE) CloseHandle(nul);
  if (!ok) {
    DWORD code = GetLastError();
    CloseHandle(read_pipe);
    err = "failed to start \"" + narrow(full.wstring()) + "\" (windows error " +
          std::to_string(static_cast<long long>(code)) + ")";
    return result;
  }
  result.started = true;

  char buf[4096];
  DWORD got = 0;
  std::string pending;
  while (ReadFile(read_pipe, buf, static_cast<DWORD>(sizeof(buf)), &got, nullptr) &&
         got > 0) {
    feed_lines(pending, buf, got, on_line, result.output);
  }
  flush_tail(pending, on_line, result.output);

  WaitForSingleObject(pi.hProcess, INFINITE);
  DWORD code = 0;
  GetExitCodeProcess(pi.hProcess, &code);
  result.exit_code = static_cast<int>(code);
  CloseHandle(pi.hThread);
  CloseHandle(pi.hProcess);
  CloseHandle(read_pipe);
  err.clear();
  return result;
}

ProcessResult run_shell(const std::string& command, const std::filesystem::path& cwd,
                        const std::function<void(const std::string&)>& on_line,
                        std::string& err) {
  std::string comspec = "cmd.exe";
  char buf[512];
  DWORD n = GetEnvironmentVariableA("ComSpec", buf, 512);
  if (n > 0 && n < 512) comspec = buf;
  return run_process(comspec, {"/C", command}, cwd, on_line, err);
}

#else  // POSIX

ProcessResult run_process(const std::string& program, const std::vector<std::string>& args,
                          const std::filesystem::path& cwd,
                          const std::function<void(const std::string&)>& on_line,
                          std::string& err) {
  ProcessResult result;
  int fds[2];
  if (pipe(fds) != 0) {
    err = std::string("pipe failed: ") + std::strerror(errno);
    return result;
  }
  std::vector<char*> argv;
  std::string prog = program;
  argv.push_back(const_cast<char*>(prog.c_str()));
  for (const std::string& arg : args) argv.push_back(const_cast<char*>(arg.c_str()));
  argv.push_back(nullptr);

  std::string cwd_str = cwd.empty() ? std::string() : cwd.string();
  pid_t pid = fork();
  if (pid < 0) {
    err = std::string("fork failed: ") + std::strerror(errno);
    close(fds[0]);
    close(fds[1]);
    return result;
  }
  if (pid == 0) {
    ::dup2(fds[1], STDOUT_FILENO);
    ::dup2(fds[1], STDERR_FILENO);
    close(fds[0]);
    close(fds[1]);
    if (!cwd_str.empty() && ::chdir(cwd_str.c_str()) != 0) _exit(126);
    ::execvp(argv[0], argv.data());
    _exit(127);
  }
  close(fds[1]);
  result.started = true;

  char buf[4096];
  ssize_t got = 0;
  std::string pending;
  while ((got = ::read(fds[0], buf, sizeof(buf))) > 0) {
    feed_lines(pending, buf, static_cast<std::size_t>(got), on_line, result.output);
  }
  flush_tail(pending, on_line, result.output);

  int status = 0;
  while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {
  }
  if (WIFEXITED(status)) {
    result.exit_code = WEXITSTATUS(status);
  } else if (WIFSIGNALED(status)) {
    result.exit_code = 128 + WTERMSIG(status);
  }
  close(fds[0]);
  err.clear();
  return result;
}

ProcessResult run_shell(const std::string& command, const std::filesystem::path& cwd,
                        const std::function<void(const std::string&)>& on_line,
                        std::string& err) {
  return run_process("/bin/sh", {"-c", command}, cwd, on_line, err);
}

#endif  // _WIN32

const char* jlink_exe_name() {
#if defined(_WIN32)
  return "JLink.exe";
#else
  return "JLinkExe";
#endif
}

std::vector<std::filesystem::path> jlink_library_candidates() {
  std::vector<std::filesystem::path> out;
#if defined(_WIN32)
  for (const std::filesystem::path& dir : segger_dirs()) {
    out.push_back(dir / "JLink_x64.dll");
    out.push_back(dir / "JLinkARM.dll");
  }
  out.emplace_back("JLink_x64.dll");
  out.emplace_back("JLinkARM.dll");
#elif defined(__APPLE__)
  out.emplace_back("/Applications/SEGGER/JLink/libjlinkarm.dylib");
  out.emplace_back("libjlinkarm.dylib");
#else
  out.emplace_back("/opt/SEGGER/JLink/libjlinkarm.so");
  out.emplace_back("/opt/SEGGER/JLink/libjlinkarm.so.9");
  out.emplace_back("libjlinkarm.so.9");
  out.emplace_back("libjlinkarm.so");
#endif
  return out;
}

std::filesystem::path find_jlink_executable() {
  std::error_code ec;
  const std::string exe = jlink_exe_name();
#if defined(_WIN32)
  // 顺序很重要：先 SEGGER 安装目录，再 PATH，且 PATH 命中必须通过身份校验。
  for (const std::filesystem::path& dir : segger_dirs()) {
    std::filesystem::path p = dir / exe;
    if (std::filesystem::is_regular_file(p, ec)) return p;
  }
  const std::wstring found = search_on_path(widen(exe));
  if (!found.empty()) {
    const std::filesystem::path candidate(found);
    if (looks_like_segger_jlink(candidate)) return candidate;
  }
#else
  for (const char* dir : {"/opt/SEGGER/JLink", "/Applications/SEGGER/JLink"}) {
    std::filesystem::path p = std::filesystem::path(dir) / exe;
    if (std::filesystem::is_regular_file(p, ec)) return p;
  }
  const char* path_env = std::getenv("PATH");
  if (path_env != nullptr) {
    std::string paths(path_env);
    std::size_t start = 0;
    while (start <= paths.size()) {
      std::size_t end = paths.find(':', start);
      std::string part = paths.substr(start, end == std::string::npos ? std::string::npos
                                                                     : end - start);
      if (!part.empty()) {
        std::filesystem::path p = std::filesystem::path(part) / exe;
        if (std::filesystem::is_regular_file(p, ec)) return p;
      }
      if (end == std::string::npos) break;
      start = end + 1;
    }
  }
#endif
  return std::filesystem::path();
}

std::string display_path(const std::filesystem::path& p) {
#if defined(_WIN32)
  return narrow(p.wstring());
#else
  return p.string();
#endif
}

void sleep_ms(int ms) {
  if (ms <= 0) return;
  std::this_thread::sleep_for(std::chrono::milliseconds(ms));
}

}  // namespace md
