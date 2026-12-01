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
#include <vector>

#include "platform.hpp"

namespace md {

// 目标板里的一个 RTT 通道（从 SEGGER_RTT_CB 里解析出来的）。
// 大小/地址来自控制块，名字是固件里 SEGGER_RTT_ConfigUpBuffer 传的字符串。
struct RttChannel {
  int index = 0;
  std::string name;
  std::uint32_t up_addr = 0;    // 上行缓冲区地址（目标侧）

  // 自己读 RTT 需要的四个地址/尺寸（JLINKARM_RTTERMINAL_* 在 H7 上绑不上，
  // 我们直接按 SEGGER RTT 的内存布局读写，兼容任意 RAM 位置）。
  std::uint32_t buf_addr = 0;
  std::uint32_t buf_size = 0;
  std::uint32_t wroff_addr = 0;
  std::uint32_t rdoff_addr = 0;
  std::uint32_t up_size = 0;    // 上行缓冲区大小
  std::uint32_t down_addr = 0;  // 下行缓冲区地址
  std::uint32_t down_size = 0;
};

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
  // RTT 终端重新绑定的结果（诊断用）：start_rc < 0 表示 START 失败。
  int rtt_start_rc() const { return rtt_start_rc_; }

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

  // 在目标 RAM 里找 SEGGER RTT 控制块（"SEGGER RTT" 魔数），解析出通道数、
  // 名字和缓冲区地址。找得到就能给 UI 列出"固件到底开了哪几个通道"；找不到
  // （比如固件把控制块放到了非常规位置）就退回"按通道号逐个试读"。
  bool rtt_scan_channels(std::vector<RttChannel>& out, std::string& err);
  // 扫描窗口（默认 0x20000000..0x20040000，覆盖常见 128~256KB SRAM）。
  void set_rtt_scan_range(std::uint32_t begin, std::uint32_t end);

 private:
  bool exec(const char* cmd, std::string& err);
  bool exec_locked(const char* cmd, std::string& err);

  DynamicLibrary lib_;
  mutable std::recursive_mutex mu_;
  std::atomic<bool> loaded_{false};
  std::atomic<bool> open_{false};
  // 默认扫三条常见 RAM：DTCM/SRAM、H7 AXI SRAM、H7 D2 SRAM1-3。
  // 用户显式 set_rtt_scan_range() 之后只扫那一段。
  std::vector<std::pair<std::uint32_t, std::uint32_t>> rtt_scan_ranges_ = {
      {0x20000000u, 0x20040000u},
      {0x24000000u, 0x24080000u},
      {0x30000000u, 0x30020000u},
  };
  int rtt_start_rc_ = -1;
  std::vector<RttChannel> rtt_chans_;
  std::uint32_t rtt_scan_begin_ = 0x20000000u;
  std::uint32_t rtt_scan_end_ = 0x20040000u;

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
  using FnWriteMem = int (*)(std::uint32_t, std::uint32_t, const void*);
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
  FnWriteMem fn_write_mem_ = nullptr;
  FnReadMemU32 fn_read_mem_u32_ = nullptr;
  FnReset fn_reset_ = nullptr;
  FnGo fn_go_ = nullptr;
  FnHalt fn_halt_ = nullptr;
  FnRttControl fn_rtt_ctl_ = nullptr;
  FnRttRead fn_rtt_read_ = nullptr;
  FnRttWrite fn_rtt_write_ = nullptr;
};

}  // namespace md
