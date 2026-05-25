#pragma once

#include <cstdint>
#include <mutex>
#include <string>

namespace md {

class JLinkDrv {
public:
  JLinkDrv() = default;
  ~JLinkDrv();

  JLinkDrv(const JLinkDrv&) = delete;
  JLinkDrv& operator=(const JLinkDrv&) = delete;

  bool load(std::string& err);
  void unload();

  bool is_loaded() const { return loaded_; }
  bool is_open() const { return open_; }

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

  void* lib_ = nullptr;
  bool loaded_ = false;
  bool open_ = false;
  mutable std::recursive_mutex mu_;

  using FnOpen = int (*)();
  using FnClose = int (*)();
  using FnExec = int (*)(const char*, int*, char*, int);
  using FnConnect = int (*)(const char*, int);
  /* JLINKARM_ReadMem(addr, len, buf [, status]) — len before buf */
  using FnReadMem = int (*)(std::uint32_t, std::uint32_t, void*, char*);
  using FnReadMemHW = int (*)(std::uint32_t, std::uint32_t, void*, char*);
  using FnReadMemEx = int (*)(std::uint32_t, int, void*, int);
  using FnReadMemU32 = int (*)(std::uint32_t, std::uint32_t, void*, void*);
  using FnReset = int (*)();
  using FnGo = int (*)();
  using FnTifSelect = int (*)(int);
  using FnRttControl = int (*)(int);
  using FnRttRead = int (*)(unsigned, char*, unsigned);
  using FnRttWrite = int (*)(unsigned, const char*, unsigned);

  FnOpen fn_open_ = nullptr;
  FnClose fn_close_ = nullptr;
  FnExec fn_exec_ = nullptr;
  FnConnect fn_connect_ = nullptr;
  FnReadMem fn_read_mem_ = nullptr;
  FnReadMemHW fn_read_mem_hw_ = nullptr;
  FnReadMemEx fn_read_mem_ex_ = nullptr;
  FnReadMemU32 fn_read_mem_u32_ = nullptr;
  FnReset fn_reset_ = nullptr;
  FnGo fn_go_ = nullptr;
  FnTifSelect fn_tif_ = nullptr;
  FnRttControl fn_rtt_ctl_ = nullptr;
  FnRttRead fn_rtt_read_ = nullptr;
  FnRttWrite fn_rtt_write_ = nullptr;
};

}  // namespace md
