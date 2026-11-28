#include "terminal.hpp"

#include <algorithm>
#include <cstring>

#if defined(_WIN32)
#include <windows.h>
#else
#include <fcntl.h>
#include <signal.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace md {

namespace {

constexpr std::size_t kMaxLines = 4000;     // 只留最近这么多行，防止长时间跑爆内存
constexpr std::size_t kMaxLineChars = 4096; // 单行上限，防止无换行输出撑爆

std::string strip_ansi(const std::string& in) {
  std::string out;
  out.reserve(in.size());
  for (std::size_t i = 0; i < in.size();) {
    const unsigned char c = static_cast<unsigned char>(in[i]);
    if (c == 0x1B && i + 1 < in.size()) {
      const char next = in[i + 1];
      if (next == '[') {
        // CSI: ESC [ 参数 终止字节(0x40-0x7E)
        std::size_t j = i + 2;
        while (j < in.size()) {
          const unsigned char b = static_cast<unsigned char>(in[j]);
          if (b >= 0x40 && b <= 0x7E) {
            ++j;
            break;
          }
          ++j;
        }
        i = j;
        continue;
      }
      if (next == ']') {
        // OSC: ESC ] ... BEL 或 ST
        std::size_t j = i + 2;
        while (j < in.size()) {
          if (in[j] == '\a') {
            ++j;
            break;
          }
          if (static_cast<unsigned char>(in[j]) == 0x1B && j + 1 < in.size() && in[j + 1] == '\\') {
            j += 2;
            break;
          }
          ++j;
        }
        i = j;
        continue;
      }
      i += 2;  // 其它两字节转义直接丢掉
      continue;
    }
    if (c == '\r') {  // 回车不产生新行
      ++i;
      continue;
    }
    if (c == '\b') {  // 退格：删掉前一个字节（够用即可）
      if (!out.empty()) out.pop_back();
      ++i;
      continue;
    }
    out.push_back(static_cast<char>(c));
    ++i;
  }
  return out;
}

}  // namespace

std::string sanitize_terminal_line(const std::string& raw) { return strip_ansi(raw); }

#if defined(_WIN32)
namespace {
// UTF-8 -> 指定代码页。cmd 的管道 stdin 仍然按 OEM(中文系统 936) 解码，
// 所以中文命令必须先转成 OEM 字节，否则会变成乱码甚至被当成续行符。
std::string utf8_to_codepage(const std::string& in, unsigned int cp) {
  if (in.empty()) return in;
  const int wlen = MultiByteToWideChar(CP_UTF8, 0, in.data(), static_cast<int>(in.size()), nullptr, 0);
  if (wlen <= 0) return in;
  std::wstring w(static_cast<std::size_t>(wlen), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, in.data(), static_cast<int>(in.size()), w.data(), wlen);
  const int n = WideCharToMultiByte(cp, 0, w.data(), wlen, nullptr, 0, nullptr, nullptr);
  if (n <= 0) return in;
  std::string out(static_cast<std::size_t>(n), '\0');
  WideCharToMultiByte(cp, 0, w.data(), wlen, out.data(), n, nullptr, nullptr);
  return out;
}
}  // namespace
#endif

TerminalSession::~TerminalSession() { stop(); }

void TerminalSession::push_line(const std::string& line) {
  std::lock_guard<std::mutex> lock(mu_);
  lines_.push_back(line);
  if (lines_.size() > kMaxLines) {
    lines_.erase(lines_.begin(), lines_.begin() + static_cast<std::ptrdiff_t>(lines_.size() - kMaxLines));
  }
}

std::vector<std::string> TerminalSession::take_lines() {
  std::vector<std::string> out;
  std::lock_guard<std::mutex> lock(mu_);
  out.swap(lines_);
  return out;
}

void TerminalSession::clear_output() {
  std::lock_guard<std::mutex> lock(mu_);
  lines_.clear();
  partial_.clear();
}

std::vector<std::string> TerminalSession::snapshot_lines() const {
  std::lock_guard<std::mutex> lock(mu_);
  return lines_;
}

#ifdef _WIN32

bool TerminalSession::start(Shell shell, const std::filesystem::path& cwd, std::string& err) {
  stop();
  quit_.store(false);
  shell_ = shell;

  SECURITY_ATTRIBUTES sa{};
  sa.nLength = sizeof(sa);
  sa.bInheritHandle = TRUE;
  sa.lpSecurityDescriptor = nullptr;

  HANDLE in_r = nullptr, in_w = nullptr, out_r = nullptr, out_w = nullptr;
  if (!CreatePipe(&in_r, &in_w, &sa, 0)) {
    err = "CreatePipe(stdin) 失败";
    return false;
  }
  if (!SetHandleInformation(in_w, HANDLE_FLAG_INHERIT, 0)) {
    CloseHandle(in_r);
    CloseHandle(in_w);
    err = "SetHandleInformation(stdin) 失败";
    return false;
  }
  if (!CreatePipe(&out_r, &out_w, &sa, 0)) {
    CloseHandle(in_r);
    CloseHandle(in_w);
    err = "CreatePipe(stdout) 失败";
    return false;
  }
  if (!SetHandleInformation(out_r, HANDLE_FLAG_INHERIT, 0)) {
    CloseHandle(in_r);
    CloseHandle(in_w);
    CloseHandle(out_r);
    CloseHandle(out_w);
    err = "SetHandleInformation(stdout) 失败";
    return false;
  }

  // chcp 65001：让 cmd 的管道输出走 UTF-8，省掉 GBK->UTF-8 的转码。
  const wchar_t* cmdline_cmd = L"cmd.exe /Q /K chcp 65001 >nul";
  const wchar_t* cmdline_ps =
      L"powershell.exe -NoLogo -NoExit -Command \"[Console]::InputEncoding=[Text.Encoding]::UTF8;[Console]::OutputEncoding=[Text.Encoding]::UTF8\"";
  const wchar_t* cmdline = shell == Shell::PowerShell ? cmdline_ps : cmdline_cmd;

  std::wstring cmd_copy(cmdline);
  STARTUPINFOW si{};
  si.cb = sizeof(si);
  si.dwFlags = STARTF_USESTDHANDLES;
  si.hStdInput = in_r;
  si.hStdOutput = out_w;
  si.hStdError = out_w;
  PROCESS_INFORMATION pi{};

  std::wstring cwd_w;
  if (!cwd.empty()) {
    cwd_w = cwd.wstring();
  }
  const BOOL ok = CreateProcessW(nullptr, cmd_copy.data(), nullptr, nullptr, TRUE,
                                 CREATE_NO_WINDOW, nullptr,
                                 cwd_w.empty() ? nullptr : cwd_w.c_str(), &si, &pi);
  // 父进程这两个端点用完就可以关，否则子进程退出后 ReadFile 不会返回 EOF。
  CloseHandle(in_r);
  CloseHandle(out_w);
  if (!ok) {
    CloseHandle(in_w);
    CloseHandle(out_r);
    err = "启动终端进程失败（CreateProcessW error " + std::to_string(GetLastError()) + "）";
    return false;
  }

  process_ = pi.hProcess;
  CloseHandle(pi.hThread);
  stdin_w_ = in_w;
  stdout_r_ = out_r;
  running_.store(true);
  reader_ = std::thread(&TerminalSession::reader_loop, this);
  return true;
}

void TerminalSession::reader_loop() {
  HANDLE h = static_cast<HANDLE>(stdout_r_);
  char buf[2048];
  std::string pending;
  while (!quit_.load()) {
    DWORD got = 0;
    const BOOL ok = ReadFile(h, buf, sizeof(buf) - 1, &got, nullptr);
    if (!ok || got == 0) {
      break;  // 子进程退出 / 管道断开
    }
    buf[got] = '\0';
    pending += sanitize_terminal_line(std::string(buf, got));

    std::size_t pos = 0;
    while (true) {
      const std::size_t nl = pending.find('\n', pos);
      if (nl == std::string::npos) break;
      std::string line = pending.substr(pos, nl - pos);
      while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
      push_line(line);
      pos = nl + 1;
    }
    pending.erase(0, pos);
    if (pending.size() > kMaxLineChars) {
      push_line(pending.substr(0, kMaxLineChars));
      pending.clear();
    }
  }
  if (!pending.empty()) {
    push_line(pending);
  }
  running_.store(false);
}

void TerminalSession::stop() {
  quit_.store(true);
  if (process_ != nullptr) {
    HANDLE h = static_cast<HANDLE>(process_);
    TerminateProcess(h, 0);
    WaitForSingleObject(h, 500);
    CloseHandle(h);
    process_ = nullptr;
  }
  if (stdin_w_ != nullptr) {
    CloseHandle(static_cast<HANDLE>(stdin_w_));
    stdin_w_ = nullptr;
  }
  if (stdout_r_ != nullptr) {
    CloseHandle(static_cast<HANDLE>(stdout_r_));
    stdout_r_ = nullptr;
  }
  if (reader_.joinable()) {
    reader_.join();
  }
  running_.store(false);
}

bool TerminalSession::send(const std::string& text) {
  if (stdin_w_ == nullptr || text.empty()) return false;
  // cmd 走 OEM 代码页，PowerShell 走 UTF-8（启动参数里已经设了 InputEncoding）。
  const std::string payload =
      shell_ == Shell::Cmd ? utf8_to_codepage(text, CP_OEMCP) : text;
  HANDLE h = static_cast<HANDLE>(stdin_w_);
  DWORD written = 0;
  return WriteFile(h, payload.data(), static_cast<DWORD>(payload.size()), &written, nullptr) != 0 &&
         written == payload.size();
}

#else  // POSIX

bool TerminalSession::start(Shell shell, const std::filesystem::path& cwd, std::string& err) {
  stop();
  quit_.store(false);
  shell_ = shell;

  int in_pipe[2], out_pipe[2];
  if (pipe(in_pipe) != 0 || pipe(out_pipe) != 0) {
    err = "pipe() 失败";
    return false;
  }
  const pid_t pid = fork();
  if (pid < 0) {
    err = "fork() 失败";
    return false;
  }
  if (pid == 0) {
    dup2(in_pipe[0], STDIN_FILENO);
    dup2(out_pipe[1], STDOUT_FILENO);
    dup2(out_pipe[1], STDERR_FILENO);
    close(in_pipe[0]);
    close(in_pipe[1]);
    close(out_pipe[0]);
    close(out_pipe[1]);
    if (!cwd.empty()) {
      (void)chdir(cwd.c_str());
    }
    if (shell == Shell::PowerShell) {
      execlp("pwsh", "pwsh", "-NoLogo", nullptr);
    } else {
      execlp("sh", "sh", "-i", nullptr);
    }
    _exit(127);
  }
  close(in_pipe[0]);
  close(out_pipe[1]);
  pid_ = static_cast<int>(pid);
  stdin_fd_ = in_pipe[1];
  stdout_fd_ = out_pipe[0];
  running_.store(true);
  reader_ = std::thread(&TerminalSession::reader_loop, this);
  return true;
}

void TerminalSession::reader_loop() {
  char buf[2048];
  std::string pending;
  while (!quit_.load()) {
    const ssize_t got = read(stdout_fd_, buf, sizeof(buf) - 1);
    if (got <= 0) break;
    pending += sanitize_terminal_line(std::string(buf, static_cast<std::size_t>(got)));
    std::size_t pos = 0;
    while (true) {
      const std::size_t nl = pending.find('\n', pos);
      if (nl == std::string::npos) break;
      push_line(pending.substr(pos, nl - pos));
      pos = nl + 1;
    }
    pending.erase(0, pos);
  }
  if (!pending.empty()) push_line(pending);
  running_.store(false);
}

void TerminalSession::stop() {
  quit_.store(true);
  if (stdin_fd_ >= 0) {
    close(stdin_fd_);
    stdin_fd_ = -1;
  }
  if (pid_ > 0) {
    kill(static_cast<pid_t>(pid_), SIGTERM);
    int status = 0;
    waitpid(static_cast<pid_t>(pid_), &status, 0);
    pid_ = -1;
  }
  if (stdout_fd_ >= 0) {
    close(stdout_fd_);
    stdout_fd_ = -1;
  }
  if (reader_.joinable()) reader_.join();
  running_.store(false);
}

bool TerminalSession::send(const std::string& text) {
  if (stdin_fd_ < 0 || text.empty()) return false;
  std::size_t off = 0;
  while (off < text.size()) {
    const ssize_t n = write(stdin_fd_, text.data() + off, text.size() - off);
    if (n <= 0) return false;
    off += static_cast<std::size_t>(n);
  }
  return true;
}

#endif

}  // namespace md
