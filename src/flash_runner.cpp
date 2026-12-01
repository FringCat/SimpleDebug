#include "flash_runner.hpp"

#include <utility>

#include "platform.hpp"

namespace md {
namespace {

bool contains(const std::string& haystack, const char* needle) {
  return haystack.find(needle) != std::string::npos;
}

}  // namespace

FlashRunner::~FlashRunner() { stop_and_join(); }

void FlashRunner::append_log(const std::string& line) {
  std::lock_guard<std::mutex> lock(mu_);
  // 上限保护：一晚上的烧录日志不该把内存吃光。
  constexpr std::size_t kMaxLogLines = 20000;
  if (logs_.size() >= kMaxLogLines) {
    logs_.erase(logs_.begin(), logs_.begin() + static_cast<std::ptrdiff_t>(kMaxLogLines / 4));
  }
  logs_.push_back(line);
}

void FlashRunner::start(const std::filesystem::path& script,
                        const std::filesystem::path& repo_root) {
  bool expected = false;
  if (!busy_.compare_exchange_strong(expected, true)) return;
  // 上一次的线程如果还没回收，先 join（take_finished 之后通常已经结束）。
  if (worker_.joinable()) worker_.join();

  cancel_.store(false);
  {
    std::lock_guard<std::mutex> lock(mu_);
    done_ = false;
    ok_ = false;
    result_msg_.clear();
    logs_.clear();
  }
  worker_ = std::thread(&FlashRunner::run, this, script, repo_root);
}

void FlashRunner::run(std::filesystem::path script, std::filesystem::path repo_root) {
  std::error_code ec;
  if (!std::filesystem::is_regular_file(script, ec)) {
    {
      std::lock_guard<std::mutex> lock(mu_);
      ok_ = false;
      done_ = true;
      result_msg_ = "命令脚本不存在: " + display_path(script);
    }
    busy_.store(false);
    return;
  }

  const std::filesystem::path exe = find_jlink_executable();
  if (exe.empty()) {
    {
      std::lock_guard<std::mutex> lock(mu_);
      ok_ = false;
      done_ = true;
      result_msg_ = std::string("找不到 ") + jlink_exe_name() +
                    "，请确认 SEGGER J-Link 已安装（Windows 默认在 "
                    "C:\\Program Files\\SEGGER\\JLink）";
    }
    busy_.store(false);
    return;
  }

  append_log("# " + display_path(exe) + " -nogui 1 -CommanderScript " + display_path(script));

  bool saw_error = false;
  bool saw_program_ok = false;
  bool saw_verify_pending = false;
  bool verify_done = false;

  std::string proc_err;
  const ProcessResult proc = run_process(
      exe.string(), {"-nogui", "1", "-CommanderScript", script.string()}, repo_root,
      [&](const std::string& line) {
        append_log(line);
        if (contains(line, "Verify failed") || contains(line, "ERROR:") ||
            contains(line, "Could not") || contains(line, "FAILED:") ||
            contains(line, "Programming failed") || contains(line, "Erase failed")) {
          saw_error = true;
        }
        if (contains(line, "Verifying flash") || contains(line, "Verifying range")) {
          saw_verify_pending = true;
        }
        if (contains(line, "100%] Done.") || contains(line, "O.K.")) {
          if (saw_verify_pending) verify_done = true;
          if (contains(line, "O.K.") || contains(line, "100%] Done.")) saw_program_ok = true;
        }
      },
      proc_err);

  const bool started = proc.started;
  if (!started) {
    append_log(std::string("启动 J-Link 失败: ") + proc_err);
  } else {
    append_log("# exit code: " + std::to_string(proc.exit_code));
  }

  // 真正的判据：进程退出码。文本标记只用来生成更友好的提示。
  bool ok = started && proc.exit_code == 0 && !saw_error && saw_program_ok;

  std::string msg;
  if (!started) {
    msg = "无法启动 J-Link: " + proc_err;
  } else if (saw_error) {
    msg = "烧录失败（J-Link 报告错误，退出码 " + std::to_string(proc.exit_code) + "）";
  } else if (proc.exit_code != 0) {
    msg = "J-Link 退出码 " + std::to_string(proc.exit_code);
  } else if (!saw_program_ok) {
    msg = "命令已执行，但没看到 O.K. 或 100%] Done. —— 请检查命令脚本内容";
    ok = false;
  } else if (saw_verify_pending && !verify_done) {
    msg = "程序写入成功，但校验未跑到 100%（可能被 verifybin 跳过）";
    ok = true;
  } else {
    msg = "烧录完成";
  }

  {
    std::lock_guard<std::mutex> lock(mu_);
    ok_ = ok;
    done_ = true;
    result_msg_ = std::move(msg);
  }
  busy_.store(false);
}

void FlashRunner::poll_logs(std::vector<std::string>& out) {
  std::lock_guard<std::mutex> lock(mu_);
  if (logs_.empty()) return;
  out.insert(out.end(), logs_.begin(), logs_.end());
  logs_.clear();
}

bool FlashRunner::take_finished(bool& ok, std::string& msg) {
  std::lock_guard<std::mutex> lock(mu_);
  if (!done_) return false;
  done_ = false;
  ok = ok_;
  msg = result_msg_;
  return true;
}

void FlashRunner::stop_and_join() {
  cancel_.store(true);
  if (worker_.joinable()) worker_.join();
}

}  // namespace md
