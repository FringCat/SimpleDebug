#pragma once

// 平台适配层：动态库加载、子进程执行、SEGGER 安装路径探测。
// 原工程只能在 Linux 上编译（dlfcn.h / popen / zenity），这里把差异收拢到一处，
// 让 JLinkDrv 与 FlashRunner 这类业务代码不必到处写 #ifdef。

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace md {

// 进程自身路径。main() 里用 argv[0] 调一次，之后靠它推 repo_root / 配置目录。
void set_program_path(const char* argv0);
std::filesystem::path program_dir();
// 可写配置目录：仓库内 tool/（存在且可写）优先，否则各平台标准位置。
std::filesystem::path config_dir(const std::filesystem::path& repo_root);

// ---------------------------------------------------------------------------
// 动态库
// ---------------------------------------------------------------------------
class DynamicLibrary {
 public:
  DynamicLibrary() = default;
  ~DynamicLibrary() { close(); }
  DynamicLibrary(const DynamicLibrary&) = delete;
  DynamicLibrary& operator=(const DynamicLibrary&) = delete;

  // 按候选顺序尝试加载，成功即停；全部失败时 err 汇总每次失败原因。
  bool load(const std::vector<std::filesystem::path>& candidates, std::string& err);
  void close();
  bool is_loaded() const { return handle_ != nullptr; }
  // 返回 nullptr 表示符号不存在（调用方需自行报错）。
  void* symbol(const char* name) const;
  const std::filesystem::path& path() const { return path_; }

 private:
  void* handle_ = nullptr;
  std::filesystem::path path_;
};

// ---------------------------------------------------------------------------
// 子进程
// ---------------------------------------------------------------------------
struct ProcessResult {
  bool started = false;
  int exit_code = -1;
  std::string output;  // stdout + stderr 合并，已转 UTF-8
};

// 直接执行（不经过 shell），args 由平台层负责转义。
// on_line 非空时按行回调（含行尾 \r 已去除），用于把 J-Link 日志实时喂给 GUI。
ProcessResult run_process(const std::string& program,
                          const std::vector<std::string>& args,
                          const std::filesystem::path& cwd,
                          const std::function<void(const std::string&)>& on_line,
                          std::string& err);

// 经平台 shell 执行（仅用于确实需要管道的场景）。
ProcessResult run_shell(const std::string& command, const std::filesystem::path& cwd,
                        const std::function<void(const std::string&)>& on_line,
                        std::string& err);

// SEGGER J-Link 可执行文件名：Windows 是 JLink.exe，其他平台是 JLinkExe。
const char* jlink_exe_name();
// 找到 J-Link 命令行工具；找不到返回 empty。
std::filesystem::path find_jlink_executable();

// 把路径转成"给人看/写日志"的 UTF-8 字符串。Windows 上 path::string() 走 ANSI 代码页，
// 遇到非 ASCII 目录会变成一串乱码（日志里那些 ????），所以统一走这个。
std::string display_path(const std::filesystem::path& p);
// libjlinkarm 的候选路径（按优先级）。
std::vector<std::filesystem::path> jlink_library_candidates();

void sleep_ms(int ms);

}  // namespace md
