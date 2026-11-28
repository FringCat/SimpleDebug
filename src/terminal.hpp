#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace md {

// 内嵌终端：起一个交互式子进程（cmd / powershell / sh），把它的 stdout/stderr
// 用管道收回成一行行文本，UI 侧轮询 take_lines() 取走。
//
// 为什么不用 _popen：那是单向且非交互的；这里需要"边跑边写"。
class TerminalSession {
 public:
  enum class Shell { Cmd, PowerShell, Sh };

  TerminalSession() = default;
  ~TerminalSession();
  TerminalSession(const TerminalSession&) = delete;
  TerminalSession& operator=(const TerminalSession&) = delete;

  // 启动子进程。cwd 为空则用当前目录。返回 false 时 err 里有原因。
  bool start(Shell shell, const std::filesystem::path& cwd, std::string& err);
  // 结束子进程（幂等）。
  void stop();
  bool running() const { return running_.load(); }

  // 原样写进子进程 stdin（调用方负责带 \r\n）。
  bool send(const std::string& text);

  // 取走自上次调用以来累积的输出行。
  std::vector<std::string> take_lines();
  void clear_output();
  std::vector<std::string> snapshot_lines() const;

 private:
  void reader_loop();
  void push_line(const std::string& line);

  Shell shell_ = Shell::Cmd;
  std::atomic<bool> running_{false};
  std::atomic<bool> quit_{false};
  std::thread reader_;

  mutable std::mutex mu_;
  std::vector<std::string> lines_;
  std::string partial_;  // 还没遇到换行的那一段

#ifdef _WIN32
  void* process_ = nullptr;  // HANDLE
  void* stdin_w_ = nullptr;  // HANDLE
  void* stdout_r_ = nullptr; // HANDLE
#else
  int pid_ = -1;
  int stdin_fd_ = -1;
  int stdout_fd_ = -1;
#endif
};

// 剥掉 ANSI 转义序列（cmd 一般不发，但 powershell/子程序可能发），
// 顺便把 \r 丢掉，免得进度条把行搅乱。
std::string sanitize_terminal_line(const std::string& raw);

}  // namespace md
