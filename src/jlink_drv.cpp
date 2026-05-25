#include "jlink_drv.hpp"

#include <cstring>
#include <dlfcn.h>

namespace md {

namespace {
constexpr const char* kLibPaths[] = {
    "/opt/SEGGER/JLink/libjlinkarm.so",
    "/opt/SEGGER/JLink/libjlinkarm.so.9",
    "libjlinkarm.so",
};
}  // namespace

JLinkDrv::~JLinkDrv() {
  close();
  unload();
}

bool JLinkDrv::load(std::string& err) {
  if (loaded_) {
    return true;
  }
  for (const char* path : kLibPaths) {
    lib_ = dlopen(path, RTLD_LAZY);
    if (lib_) {
      break;
    }
  }
  if (!lib_) {
    err = "cannot load libjlinkarm.so (install SEGGER J-Link)";
    return false;
  }

  auto sym = [&](const char* name) -> void* { return dlsym(lib_, name); };

  fn_open_ = reinterpret_cast<FnOpen>(sym("JLINKARM_Open"));
  fn_close_ = reinterpret_cast<FnClose>(sym("JLINKARM_Close"));
  fn_exec_ = reinterpret_cast<FnExec>(sym("JLINKARM_ExecCommand"));
  fn_connect_ = reinterpret_cast<FnConnect>(sym("JLINKARM_Connect"));
  fn_read_mem_ = reinterpret_cast<FnReadMem>(sym("JLINKARM_ReadMem"));
  fn_read_mem_hw_ = reinterpret_cast<FnReadMemHW>(sym("JLINKARM_ReadMemHW"));
  fn_read_mem_ex_ = reinterpret_cast<FnReadMemEx>(sym("JLINKARM_ReadMemEx"));
  fn_read_mem_u32_ = reinterpret_cast<FnReadMemU32>(sym("JLINKARM_ReadMemU32"));
  fn_reset_ = reinterpret_cast<FnReset>(sym("JLINKARM_Reset"));
  fn_go_ = reinterpret_cast<FnGo>(sym("JLINKARM_Go"));
  fn_tif_ = reinterpret_cast<FnTifSelect>(sym("JLINKARM_TIF_Select"));
  fn_rtt_ctl_ = reinterpret_cast<FnRttControl>(sym("JLINK_RTTERMINAL_Control"));
  fn_rtt_read_ = reinterpret_cast<FnRttRead>(sym("JLINK_RTTERMINAL_Read"));
  fn_rtt_write_ = reinterpret_cast<FnRttWrite>(sym("JLINK_RTTERMINAL_Write"));

  if (!fn_open_ || !fn_close_ || !fn_exec_ || (!fn_read_mem_ && !fn_read_mem_ex_) ||
      !fn_reset_ ||
      !fn_go_ || !fn_tif_) {
    err = "libjlinkarm missing required symbols";
    unload();
    return false;
  }

  loaded_ = true;
  return true;
}

void JLinkDrv::unload() {
  if (lib_) {
    dlclose(lib_);
    lib_ = nullptr;
  }
  loaded_ = false;
}

bool JLinkDrv::open(std::string& err) {
  std::lock_guard<std::recursive_mutex> lock(mu_);
  if (!loaded_ && !load(err)) {
    return false;
  }
  if (open_) {
    return true;
  }
  if (fn_open_() < 0) {
    err = "JLINKARM_Open failed";
    return false;
  }
  open_ = true;
  return true;
}

void JLinkDrv::close() {
  std::lock_guard<std::recursive_mutex> lock(mu_);
  if (open_ && fn_close_) {
    fn_close_();
  }
  open_ = false;
}

bool JLinkDrv::exec(const char* cmd, std::string& err) {
  if (!fn_exec_) {
    err = "ExecCommand unavailable";
    return false;
  }
  if (fn_exec_(cmd, nullptr, nullptr, 0) < 0) {
    err = std::string("ExecCommand failed: ") + cmd;
    return false;
  }
  return true;
}

bool JLinkDrv::connect_swd(const char* device, int speed_khz, std::string& err) {
  std::lock_guard<std::recursive_mutex> lock(mu_);
  if (!open(err)) {
    return false;
  }
  if (fn_tif_) {
    fn_tif_(1);  // SWD
  }
  char buf[128];
  snprintf(buf, sizeof(buf), "Device = %s", device);
  if (!exec(buf, err)) {
    return false;
  }
  snprintf(buf, sizeof(buf), "Speed %d", speed_khz);
  if (!exec(buf, err)) {
    return false;
  }
  if (!exec("connect", err)) {
    return false;
  }
  return true;
}

bool JLinkDrv::reset_and_go(std::string& err) {
  std::lock_guard<std::recursive_mutex> lock(mu_);
  if (!exec("r", err)) {
    if (fn_reset_) {
      fn_reset_();
    }
  }
  if (!exec("g", err)) {
    if (fn_go_) {
      fn_go_();
    }
  }
  return true;
}

bool JLinkDrv::read_u32(std::uint32_t addr, std::uint32_t& value, std::string& err) {
  std::uint8_t buf[4]{};
  if (!read_mem_bytes(addr, buf, 4, err)) {
    return false;
  }
  value = static_cast<std::uint32_t>(buf[0]) |
          (static_cast<std::uint32_t>(buf[1]) << 8) |
          (static_cast<std::uint32_t>(buf[2]) << 16) |
          (static_cast<std::uint32_t>(buf[3]) << 24);
  return true;
}

bool JLinkDrv::ensure_running(std::string& err) {
  std::lock_guard<std::recursive_mutex> lock(mu_);
  if (!open_) {
    err = "J-Link not open";
    return false;
  }
  if (exec("g", err)) {
    return true;
  }
  if (fn_go_) {
    fn_go_();
    return true;
  }
  return false;
}

bool JLinkDrv::read_mem_bytes(std::uint32_t addr, std::uint8_t* dst, int nbytes,
                              std::string& err) {
  if (nbytes <= 0 || dst == nullptr) {
    err = "invalid read";
    return false;
  }
  std::lock_guard<std::recursive_mutex> lock(mu_);

  if (fn_read_mem_hw_) {
    char status[256]{};
    const int rc =
        fn_read_mem_hw_(addr, static_cast<std::uint32_t>(nbytes), dst, status);
    if (rc == 0) {
      return true;
    }
    err = status[0] ? status : "ReadMemHW failed";
  }

  if (nbytes == 4 && (addr % 4) == 0 && fn_read_mem_u32_) {
    std::uint32_t word = 0;
    std::uint8_t status = 0;
    const int n = fn_read_mem_u32_(addr, 1, &word, &status);
    if (n == 1 && status == 0) {
      std::memcpy(dst, &word, 4);
      return true;
    }
  }

  if (fn_read_mem_) {
    char status[256]{};
    const int rc =
        fn_read_mem_(addr, static_cast<std::uint32_t>(nbytes), dst, status);
    if (rc == 0) {
      return true;
    }
    err = status[0] ? status : "ReadMem failed";
  }

  if (fn_read_mem_ex_) {
    constexpr int kAccess8 = 1;
    const int n = fn_read_mem_ex_(addr, nbytes, dst, kAccess8);
    if (n >= nbytes) {
      return true;
    }
    if (n < 0) {
      err = "ReadMemEx failed";
      return false;
    }
    err = "ReadMemEx short read (" + std::to_string(n) + "/" +
          std::to_string(nbytes) + ")";
    return false;
  }

  if (err.empty()) {
    err = "ReadMem unavailable";
  }
  return false;
}

bool JLinkDrv::rtt_start(std::string& err) {
  std::lock_guard<std::recursive_mutex> lock(mu_);
  return exec("RTTStart", err);
}

bool JLinkDrv::rtt_stop(std::string& err) {
  std::lock_guard<std::recursive_mutex> lock(mu_);
  return exec("RTTStop", err);
}

int JLinkDrv::rtt_read(std::uint32_t channel, char* buf, int cap) {
  std::lock_guard<std::recursive_mutex> lock(mu_);
  if (!fn_rtt_read_) {
    return 0;
  }
  return fn_rtt_read_(channel, buf, static_cast<unsigned>(cap));
}

int JLinkDrv::rtt_write(std::uint32_t channel, const char* buf, int len) {
  std::lock_guard<std::recursive_mutex> lock(mu_);
  if (!fn_rtt_write_) {
    return 0;
  }
  return fn_rtt_write_(channel, buf, static_cast<unsigned>(len));
}

}  // namespace md
