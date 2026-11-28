#pragma once

// 烧录任务执行器。旧实现有两个硬伤：
//   1) worker 线程 detach 掉，App::shutdown() 里直接 delete impl_ 会在烧录中途 UAF；
//   2) 用 popen + pclose 的返回值当退出码（pclose 返回的是 wait status，32512 = 127 << 8），
//      并且把命令拼成 `cd "<repo>" && JLinkExe ...` —— 路径里有空格或者引号就废了。
// 现在改成：进程 API 直接给退出码、参数逐个传递、线程 join 回收。

#include <atomic>
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace md {

class FlashRunner {
 public:
  FlashRunner() = default;
  ~FlashRunner();
  FlashRunner(const FlashRunner&) = delete;
  FlashRunner& operator=(const FlashRunner&) = delete;

  void start(const std::filesystem::path& script,
             const std::filesystem::path& repo_root);
  bool busy() const { return busy_.load(); }

  void poll_logs(std::vector<std::string>& out);
  bool take_finished(bool& ok, std::string& msg);

  // 退出前调用：设置取消标志并 join 工作线程（J-Link 不会真的被打断，
  // 但至少不会让线程访问已析构的对象）。
  void stop_and_join();

 private:
  void run(std::filesystem::path script, std::filesystem::path repo_root);
  void append_log(const std::string& line);

  std::thread worker_;
  std::atomic<bool> busy_{false};
  std::atomic<bool> cancel_{false};
  std::mutex mu_;
  std::vector<std::string> logs_;
  bool done_ = false;
  bool ok_ = false;
  std::string result_msg_;
};

}  // namespace md
