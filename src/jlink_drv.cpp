#include "jlink_drv.hpp"

#include <cstdio>
#include <cstring>
#include <sstream>
#include <vector>

namespace md {
namespace {

std::string hex32(std::uint32_t value) {
  char buf[16];
  std::snprintf(buf, sizeof(buf), "0x%08X", value);
  return buf;
}

// 一个命名符号必须存在；缺了它整库就被判为不可用。
template <typename T>
void require_symbol(DynamicLibrary& lib, const char* name, T& slot, std::vector<std::string>& missing) {
  void* raw = lib.symbol(name);
  if (raw == nullptr) {
    missing.push_back(name);
    return;
  }
  slot = reinterpret_cast<T>(raw);
}

bool any_symbol(DynamicLibrary& lib, std::initializer_list<const char*> names) {
  for (const char* name : names) {
    if (lib.symbol(name) != nullptr) return true;
  }
  return false;
}

}  // namespace

JLinkDrv::~JLinkDrv() { unload(); }

bool JLinkDrv::load(std::string& err) {
  std::lock_guard<std::recursive_mutex> lock(mu_);
  if (loaded_.load()) return true;

  if (!lib_.load(jlink_library_candidates(), err)) return false;

  std::vector<std::string> missing;
  require_symbol(lib_, "JLINKARM_Open", fn_open_, missing);
  require_symbol(lib_, "JLINKARM_Close", fn_close_, missing);
  require_symbol(lib_, "JLINKARM_ExecCommand", fn_exec_, missing);
  require_symbol(lib_, "JLINKARM_TIF_Select", fn_tif_, missing);
  require_symbol(lib_, "JLINKARM_Reset", fn_reset_, missing);
  require_symbol(lib_, "JLINKARM_Go", fn_go_, missing);
  if (!any_symbol(lib_, {"JLINKARM_ReadMemHW", "JLINKARM_ReadMem",
                         "JLINKARM_ReadMemEx", "JLINKARM_ReadMemU32"})) {
    missing.push_back("JLINKARM_ReadMem*");
  }
  if (!missing.empty()) {
    std::string list;
    for (const std::string& name : missing) list += "\n  " + name;
    err = "jlinkarm library is missing required symbols (" + lib_.path().string() + "):" + list;
    lib_.close();
    return false;
  }

  // 以下符号随版本可能缺失，缺了只降级不报错。
  fn_set_speed_ = reinterpret_cast<FnSetSpeed>(lib_.symbol("JLINKARM_SetSpeed"));
  fn_connect_ = reinterpret_cast<FnConnect>(lib_.symbol("JLINKARM_Connect"));
  fn_halt_ = reinterpret_cast<FnHalt>(lib_.symbol("JLINKARM_Halt"));
  fn_read_mem_ = reinterpret_cast<FnReadMem>(lib_.symbol("JLINKARM_ReadMem"));
  fn_read_mem_hw_ = reinterpret_cast<FnReadMemHW>(lib_.symbol("JLINKARM_ReadMemHW"));
  fn_read_mem_ex_ = reinterpret_cast<FnReadMemEx>(lib_.symbol("JLINKARM_ReadMemEx"));
  fn_read_mem_u32_ = reinterpret_cast<FnReadMemU32>(lib_.symbol("JLINKARM_ReadMemU32"));
  fn_rtt_ctl_ = reinterpret_cast<FnRttControl>(lib_.symbol("JLINKARM_RTTERMINAL_Control"));
  fn_rtt_read_ = reinterpret_cast<FnRttRead>(lib_.symbol("JLINKARM_RTTERMINAL_Read"));
  fn_rtt_write_ = reinterpret_cast<FnRttWrite>(lib_.symbol("JLINKARM_RTTERMINAL_Write"));

  loaded_.store(true);
  err.clear();
  return true;
}

void JLinkDrv::unload() {
  std::lock_guard<std::recursive_mutex> lock(mu_);
  if (loaded_.load() && open_.load() && fn_close_ != nullptr) fn_close_();
  open_.store(false);
  loaded_.store(false);
  lib_.close();
  fn_open_ = nullptr;
  fn_close_ = nullptr;
  fn_exec_ = nullptr;
  fn_tif_ = nullptr;
  fn_connect_ = nullptr;
  fn_set_speed_ = nullptr;
  fn_read_mem_ = nullptr;
  fn_read_mem_hw_ = nullptr;
  fn_read_mem_ex_ = nullptr;
  fn_read_mem_u32_ = nullptr;
  fn_reset_ = nullptr;
  fn_go_ = nullptr;
  fn_halt_ = nullptr;
  fn_rtt_ctl_ = nullptr;
  fn_rtt_read_ = nullptr;
  fn_rtt_write_ = nullptr;
}

bool JLinkDrv::is_loaded() const { return loaded_.load(); }
bool JLinkDrv::is_open() const { return open_.load(); }

std::string JLinkDrv::library_path() const {
  std::lock_guard<std::recursive_mutex> lock(mu_);
  return lib_.path().string();
}

bool JLinkDrv::exec_locked(const char* cmd, std::string& err) {
  char response[512] = {0};
  const int rc = fn_exec_(cmd, response, static_cast<int>(sizeof(response) - 1));
  if (rc < 0) {
    std::ostringstream os;
    os << "J-Link command failed (" << rc << "): " << cmd;
    if (response[0] != '\0') os << " -> " << response;
    err = os.str();
    return false;
  }
  err.clear();
  return true;
}

bool JLinkDrv::exec(const char* cmd, std::string& err) {
  std::lock_guard<std::recursive_mutex> lock(mu_);
  if (!loaded_.load()) {
    err = "jlinkarm library is not loaded";
    return false;
  }
  return exec_locked(cmd, err);
}

bool JLinkDrv::open(std::string& err) {
  std::lock_guard<std::recursive_mutex> lock(mu_);
  if (!loaded_.load()) {
    err = "jlinkarm library is not loaded";
    return false;
  }
  if (fn_open_() < 0) {
    err = "连不上 J-Link 探针（驱动已加载: " + display_path(lib_.path()) +
          "）。请检查：USB 线是否插好；探针是否被 J-Flash / Ozone / Keil 占用；"
          "设备管理器里是否出现了无法识别的 SEGGER 设备。";
    return false;
  }
  err.clear();
  return true;
}

void JLinkDrv::close() {
  std::lock_guard<std::recursive_mutex> lock(mu_);
  if (!loaded_.load()) {
    open_.store(false);
    return;
  }
  if (fn_close_ != nullptr) fn_close_();
  open_.store(false);
}

bool JLinkDrv::connect_swd(const char* device, int speed_khz, std::string& err) {
  std::lock_guard<std::recursive_mutex> lock(mu_);
  if (!loaded_.load()) {
    err = "jlinkarm library is not loaded";
    return false;
  }

  // SWD = 1, JTAG = 0
  if (fn_tif_(1) < 0) {
    err = "JLINKARM_TIF_Select(SWD) failed";
    return false;
  }

  std::string ignored;
  if (device != nullptr && device[0] != '\0') {
    std::ostringstream os;
    os << "Device = " << device;
    exec_locked(os.str().c_str(), ignored);
  }
  if (speed_khz > 0) {
    std::ostringstream os;
    os << "Speed " << speed_khz;
    exec_locked(os.str().c_str(), ignored);
  }

  std::string connect_err;
  bool connected = exec_locked("connect", connect_err);
  if (!connected && fn_connect_ != nullptr) {
    if (fn_set_speed_ != nullptr) fn_set_speed_(speed_khz);
    connected = (fn_connect_() >= 0);
    if (connected) connect_err.clear();
  }
  if (!connected) {
    err = connect_err.empty() ? "target connect failed" : connect_err;
    return false;
  }

  open_.store(true);
  err.clear();
  return true;
}

bool JLinkDrv::reset_and_go(std::string& err) {
  std::lock_guard<std::recursive_mutex> lock(mu_);
  if (!loaded_.load()) {
    err = "jlinkarm library is not loaded";
    return false;
  }
  std::string ignored;
  const bool reset_ok = exec_locked("r", ignored);
  const bool go_ok = reset_ok && exec_locked("g", ignored);
  if (go_ok) {
    err.clear();
    return true;
  }
  if (fn_reset_ != nullptr) fn_reset_();
  if (fn_go_ != nullptr && fn_go_() < 0) {
    err = "failed to restart the target (both script and API calls failed)";
    return false;
  }
  err.clear();
  return true;
}

bool JLinkDrv::read_mem_bytes(std::uint32_t addr, std::uint8_t* dst, int nbytes,
                             std::string& err) {
  std::lock_guard<std::recursive_mutex> lock(mu_);
  if (!open_.load()) {
    err = "J-Link is not connected";
    return false;
  }
  if (nbytes <= 0) return true;
  if (dst == nullptr) {
    err = "read_mem_bytes: null destination";
    return false;
  }

  const auto n = static_cast<std::uint32_t>(nbytes);
  // 1) 硬件加速路径：最通用，不要求对齐。
  if (fn_read_mem_hw_ != nullptr) {
    const int rc = fn_read_mem_hw_(addr, n, dst);
    if (rc == nbytes) return true;
  }
  // 2) 按字读：只对 4 字节对齐且长度为 4 的倍数有效，结果先落临时缓冲避免未对齐写。
  if (fn_read_mem_u32_ != nullptr && (addr % 4u) == 0u && (n % 4u) == 0u) {
    std::vector<std::uint32_t> words(n / 4u);
    const int rc = fn_read_mem_u32_(addr, n / 4u, words.data(), nullptr);
    if (rc >= 0) {
      std::memcpy(dst, words.data(), n);
      return true;
    }
  }
  // 3) 普通路径。
  if (fn_read_mem_ != nullptr) {
    const int rc = fn_read_mem_(addr, n, dst);
    if (rc == nbytes) return true;
  }
  // 4) 老版本够不着的兜底：ReadMemEx，按地址对齐选访问宽度（jlinkarm.h: 1/2/4）。
  if (fn_read_mem_ex_ != nullptr) {
    std::uint8_t width = 1;
    if ((addr % 4u) == 0u && (n % 4u) == 0u) {
      width = 4;
    } else if ((addr % 2u) == 0u && (n % 2u) == 0u) {
      width = 2;
    }
    const int rc = fn_read_mem_ex_(addr, n, dst, width);
    if (rc == nbytes) return true;
  }

  err = "memory read failed at " + hex32(addr) + " (" + std::to_string(nbytes) + " bytes)";
  return false;
}

bool JLinkDrv::read_u32(std::uint32_t addr, std::uint32_t& value, std::string& err) {
  std::uint8_t raw[4] = {0, 0, 0, 0};
  if (!read_mem_bytes(addr, raw, 4, err)) return false;
  value = static_cast<std::uint32_t>(raw[0]) | (static_cast<std::uint32_t>(raw[1]) << 8) |
          (static_cast<std::uint32_t>(raw[2]) << 16) |
          (static_cast<std::uint32_t>(raw[3]) << 24);
  return true;
}

bool JLinkDrv::ensure_running(std::string& err) {
  std::lock_guard<std::recursive_mutex> lock(mu_);
  if (!loaded_.load()) {
    err = "jlinkarm library is not loaded";
    return false;
  }
  std::string ignored;
  if (exec_locked("g", ignored)) {
    err.clear();
    return true;
  }
  if (fn_go_ != nullptr && fn_go_() >= 0) {
    err.clear();
    return true;
  }
  err = "failed to resume the target (g / JLINKARM_Go both failed)";
  return false;
}

bool JLinkDrv::rtt_start(std::string& err) {
  std::lock_guard<std::recursive_mutex> lock(mu_);
  if (fn_rtt_ctl_ == nullptr) {
    err = "this jlinkarm build has no RTT support (JLINKARM_RTTERMINAL_Control not found)";
    return false;
  }
  // 0 = Start，1 = Stop
  const int rc = fn_rtt_ctl_(0, nullptr);
  if (rc < 0) {
    err = "RTT start failed (" + std::to_string(rc) +
          "); 目标固件是否调用了 SEGGER_RTT_Init()?";
    return false;
  }
  err.clear();
  return true;
}

bool JLinkDrv::rtt_stop(std::string& err) {
  std::lock_guard<std::recursive_mutex> lock(mu_);
  if (fn_rtt_ctl_ == nullptr) return true;
  fn_rtt_ctl_(1, nullptr);
  err.clear();
  return true;
}

int JLinkDrv::rtt_read(std::uint32_t channel, char* buf, int cap) {
  std::lock_guard<std::recursive_mutex> lock(mu_);
  if (fn_rtt_read_ == nullptr || buf == nullptr || cap <= 0) return -1;
  return fn_rtt_read_(channel, buf, cap);
}

int JLinkDrv::rtt_write(std::uint32_t channel, const char* buf, int len) {
  std::lock_guard<std::recursive_mutex> lock(mu_);
  if (fn_rtt_write_ == nullptr || buf == nullptr || len <= 0) return -1;
  return fn_rtt_write_(channel, buf, len);
}

}  // namespace md
