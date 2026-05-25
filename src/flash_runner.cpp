#include "flash_runner.hpp"

#include <array>
#include <cstdio>

namespace md {

void FlashRunner::start(const std::filesystem::path& script,
                      const std::filesystem::path& repo_root) {
  if (busy_.load()) {
    return;
  }
  busy_.store(true);
  {
    std::lock_guard<std::mutex> lock(mu_);
    logs_.clear();
    done_ = false;
  }
  worker_ = std::thread(&FlashRunner::run, this, script, repo_root);
  worker_.detach();
}

void FlashRunner::run(std::filesystem::path script,
                      std::filesystem::path repo_root) {
  std::string cmd = "cd \"" + repo_root.string() + "\" && JLinkExe -nogui 1 -CommanderScript \"" +
                    script.string() + "\" 2>&1";
  FILE* pipe = popen(cmd.c_str(), "r");
  bool ok = false;
  std::string msg = "Flash failed";

  if (pipe) {
    bool saw_program_ok = false;
    bool saw_error = false;
    std::array<char, 512> buf{};
    while (fgets(buf.data(), static_cast<int>(buf.size()), pipe)) {
      std::lock_guard<std::mutex> lock(mu_);
      std::string line = buf.data();
      if (!line.empty() && line.back() == '\n') {
        line.pop_back();
      }
      logs_.push_back(line);
      if (line.find("Verify failed") != std::string::npos ||
          line.find("ERROR:") != std::string::npos ||
          line.find("Could not") != std::string::npos) {
        saw_error = true;
      }
      if (line.find("Verifying flash") != std::string::npos &&
          line.find("100%] Done.") != std::string::npos) {
        saw_program_ok = true;
      }
      if (line == "O.K." ||
          (line.size() >= 4 && line.find("O.K.") != std::string::npos &&
           line.find("Verify failed") == std::string::npos &&
           line.find("ERROR") == std::string::npos)) {
        saw_program_ok = true;
      }
    }
    const int code = pclose(pipe);
    ok = !saw_error && code == 0 && saw_program_ok;
    if (ok) {
      msg = "Flash OK";
    } else if (saw_error) {
      msg = "Flash failed (see log)";
    } else {
      msg = "Flash failed (exit " + std::to_string(code) + ")";
    }
  }

  {
    std::lock_guard<std::mutex> lock(mu_);
    done_ = true;
    ok_ = ok;
    result_msg_ = msg;
  }
  busy_.store(false);
}

void FlashRunner::poll_logs(std::vector<std::string>& out) {
  std::lock_guard<std::mutex> lock(mu_);
  out.insert(out.end(), logs_.begin(), logs_.end());
  logs_.clear();
}

bool FlashRunner::take_finished(bool& ok, std::string& msg) {
  std::lock_guard<std::mutex> lock(mu_);
  if (!done_) {
    return false;
  }
  ok = ok_;
  msg = result_msg_;
  done_ = false;
  return true;
}

}  // namespace md
