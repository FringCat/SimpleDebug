#pragma once

#include <atomic>
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace md {

class FlashRunner {
public:
  void start(const std::filesystem::path& script,
             const std::filesystem::path& repo_root);
  bool busy() const { return busy_.load(); }

  void poll_logs(std::vector<std::string>& out);
  bool take_finished(bool& ok, std::string& msg);

private:
  void run(std::filesystem::path script, std::filesystem::path repo_root);

  std::thread worker_;
  std::atomic<bool> busy_{false};
  std::mutex mu_;
  std::vector<std::string> logs_;
  bool done_ = false;
  bool ok_ = false;
  std::string result_msg_;
};

}  // namespace md
