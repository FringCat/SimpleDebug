#pragma once

// J-Link 动态库封装。原来的实现只认 dlopen + /opt/SEGGER/JLink，
// 这里改成经 platform.hpp 的 DynamicLibrary，Windows 上加载 JLink_x64.dll / JLinkARM.dll。
//
// 注意：函数指针类型严格按 jlinkarm.h 的真实签名声明。旧代码把
// JLINKARM_ExecCommand（3 参）按 4 参调用、把 JLINKARM_Connect（0 参）声明成 2 参，
// x86-64 上恰好"能跑"，但一开优化/换 ABI 就会踩栈，这里一并修正。

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>

#include "platform.hpp"

namespace md {

class JLinkDrv {
 public:
  JLinkDrv() = default;
  ~JLinkDrv();

  JLinkDrv(const JLinkDrv&) = delete;
  JLinkDrv& operator=(const JLinkDrv&) = delete;

  bool load(std::string& err);
  void unload();

  bool is_loaded() const;
  bool is_open() const;
  // 实际加载到的库路径，出错时用来告诉用户"你到底加载了哪个 DLL"。
  std::string library_path() const;

  bool open(std::string& err);
  void close();

  bool connect_swd(const char* device, int speed_khz, std::string& err);
  bool reset_and_go(std::string& err);

  bool read_mem_bytes(std::uint32_t addr, std::uint8_t* dst, int nbytes,
                      std::string& err);
  bool read_u32(std::uint32_t addr, std::uint32_t& value, std::string& err);
  bool ensure_running(std::string& err);

  bool rtt_start(std::string& err);
  bool rtt_stop(std::string& err);
  int rtt_read(std::uint32_t channel, char* buf, int cap);
  int rtt_write(std::uint32_t channel, const char* buf, int len);

 private:
  bool exec(const char* cmd, std::string& err);
  bool exec_locked(const char* cmd, std::string& err);

  DynamicLibrary lib_;
  mutable std::recursive_mutex mu_;
  std::atomic<bool> loaded_{false};
  std::atomic<bool> open_{false};

  // ---- jlinkarm.h 中的真实签名 ----
  using FnOpen = int (*)();
  using FnClose = int (*)();
  using FnExec = int (*)(const char*, char*, int);
  using FnTifSelect = int (*)(int);
  using FnConnect = int (*)();
  using FnSetSpeed = int (*)(int);
  using FnReadMem = int (*)(std::uint32_t, std::uint32_t, void*);
  using FnReadMemHW = int (*)(std::uint32_t, std::uint32_t, void*);
  using FnReadMemEx = int (*)(std::uint32_t, std::uint32_t, void*, std::uint8_t);
  using FnReadMemU32 = int (*)(std::uint32_t, std::uint32_t, std::uint32_t*,
                               std::uint8_t*);
  using FnReset = int (*)();
  using FnGo = int (*)();
  using FnHalt = int (*)();
  using FnRttControl = int (*)(int, void*);
  using FnRttRead = int (*)(std::uint32_t, char*, int);
  using FnRttWrite = int (*)(std::uint32_t, const char*, int);

  FnOpen fn_open_ = nullptr;
  FnClose fn_close_ = nullptr;
  FnExec fn_exec_ = nullptr;
  FnTifSelect fn_tif_ = nullptr;
  FnConnect fn_connect_ = nullptr;
  FnSetSpeed fn_set_speed_ = nullptr;
  FnReadMem fn_read_mem_ = nullptr;
  FnReadMemHW fn_read_mem_hw_ = nullptr;
  FnReadMemEx fn_read_mem_ex_ = nullptr;
  FnReadMemU32 fn_read_mem_u32_ = nullptr;
  FnReset fn_reset_ = nullptr;
  FnGo fn_go_ = nullptr;
  FnHalt fn_halt_ = nullptr;
  FnRttControl fn_rtt_ctl_ = nullptr;
  FnRttRead fn_rtt_read_ = nullptr;
  FnRttWrite fn_rtt_write_ = nullptr;
};

}  // namespace md
