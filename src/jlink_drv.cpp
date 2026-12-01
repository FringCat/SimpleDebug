#include "jlink_drv.hpp"

#include <cstdio>
#include <algorithm>
#include <chrono>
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

namespace {
// 没有硬件时用来验证 RTT 面板的假数据源：设置环境变量 SIMPLEDEBUG_FAKE_RTT=1
// 后，扫描返回两个通道、读取按时间生成递增的文本（终端风格 + 遥测风格）。
// 只想看界面时很方便，正式调试硬件时不要设这个变量。
bool fake_rtt_enabled() {
  static int cached = -1;
  if (cached < 0) {
    const char* v = std::getenv("SIMPLEDEBUG_FAKE_RTT");
    cached = (v != nullptr && v[0] != '\0' && v[0] != '0') ? 1 : 0;
  }
  return cached == 1;
}

std::uint64_t fake_now_ms() {
  using namespace std::chrono;
  return static_cast<std::uint64_t>(
      duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count());
}
}  // namespace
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
  fn_write_mem_ = reinterpret_cast<FnWriteMem>(lib_.symbol("JLINKARM_WriteMem"));
  fn_read_mem_hw_ = reinterpret_cast<FnReadMemHW>(lib_.symbol("JLINKARM_ReadMemHW"));
  fn_read_mem_ex_ = reinterpret_cast<FnReadMemEx>(lib_.symbol("JLINKARM_ReadMemEx"));
  fn_read_mem_u32_ = reinterpret_cast<FnReadMemU32>(lib_.symbol("JLINKARM_ReadMemU32"));
  fn_rtt_ctl_ = reinterpret_cast<FnRttControl>(lib_.symbol("JLINKARM_RTTERMINAL_Control") != nullptr ? lib_.symbol("JLINKARM_RTTERMINAL_Control") : lib_.symbol("JLINK_RTTERMINAL_Control"));
  fn_rtt_read_ = reinterpret_cast<FnRttRead>(lib_.symbol("JLINKARM_RTTERMINAL_Read") != nullptr ? lib_.symbol("JLINKARM_RTTERMINAL_Read") : lib_.symbol("JLINK_RTTERMINAL_Read"));
  fn_rtt_write_ = reinterpret_cast<FnRttWrite>(lib_.symbol("JLINKARM_RTTERMINAL_Write") != nullptr ? lib_.symbol("JLINKARM_RTTERMINAL_Write") : lib_.symbol("JLINK_RTTERMINAL_Write"));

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
  fn_write_mem_ = nullptr;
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

  // 顺序对齐 J-Link Commander 的 `si / speed / device / connect`：
  // 先用 API 设速度，再设器件，最后用 API 连接（命令行里的 connect 就是走 API）。
  // 之前是 device → Speed → ExecCommand("connect")，在 STM32H750XB 上会触发
  // 设备初始化脚本报 "File function InitStep() returned with error code -1"。
  std::string ignored;
  if (speed_khz > 0) {
    if (fn_set_speed_ != nullptr) {
      fn_set_speed_(speed_khz);
    } else {
      std::ostringstream os;
      os << "Speed " << speed_khz;
      exec_locked(os.str().c_str(), ignored);
    }
  }
  if (device != nullptr && device[0] != '\0') {
    std::ostringstream os;
    os << "Device = " << device;
    exec_locked(os.str().c_str(), ignored);
  }

  std::string connect_err;
  bool connected = false;
  if (fn_connect_ != nullptr) {
    connected = (fn_connect_() >= 0);
    if (!connected) {
      connect_err = "JLINKARM_Connect failed (see SEGGER dialog)";
    }
  }
  if (!connected) {
    connected = exec_locked("connect", connect_err);
  }
  if (!connected) {
    err = connect_err.empty() ? "target connect failed" : connect_err;
    // 探针能开、但目标不响应（SWD 握不上手）时给出可执行的排查顺序，
    // 别只丢一句 "connect failed"。实测野火 H750 板最常见是没独立供电。
    err += "。排查顺序：① 小板子是否单独供电（J-Link 不给目标供电）"
           "② SWD 排线是否插牢/插在 JTAG 口 ③ BOOT0 拨码是否被改"
           "④ 目标是否被别的程序 halt 住";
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
  if (buf == nullptr || cap <= 0) return -1;
  if (fake_rtt_enabled()) {
    // 每 200ms 给每个通道吐一行，模拟真实固件的输出节奏。
    static std::uint64_t last_ms[8] = {0};
    static unsigned counter[8] = {0};
    const std::uint64_t now = fake_now_ms();
    const std::size_t ch = channel < 8 ? channel : 0;
    if (now - last_ms[ch] < 200) return 0;
    last_ms[ch] = now;
    ++counter[ch];
    char line[128];
    int n = 0;
    if (ch == 0) {
      n = std::snprintf(line, sizeof(line), "tick=%u  vbus=%.2f  rpm=%d\n", counter[0],
                        24.0 + 0.1 * static_cast<double>(counter[0] % 7),
                        1200 + static_cast<int>(counter[0] % 30));
    } else {
      n = std::snprintf(line, sizeof(line), "ch1 pkt %u: 01 A5 %02X %02X\n", counter[1],
                        static_cast<unsigned>(counter[1] & 0xFF),
                        static_cast<unsigned>((counter[1] * 7) & 0xFF));
    }
    if (n <= 0) return 0;
    if (n > cap) n = cap;
    std::memcpy(buf, line, static_cast<std::size_t>(n));
    return n;
  }
  // 自己按 SEGGER RTT 的内存布局读：JLINKARM_RTTERMINAL_* 在 H7（AXI SRAM）
  // 上返回 -1、一直接不到数据，而目标侧的 WrOff 明明在往前走。这里读
  // WrOff/RdOff、按环形缓冲搬运、再把 RdOff 写回去，完全不依赖 DLL 的终端。
  if (!rtt_chans_.empty() && fn_write_mem_ != nullptr) {
    const RttChannel* ch = nullptr;
    for (const auto& c : rtt_chans_) {
      if (c.index == static_cast<int>(channel)) {
        ch = &c;
        break;
      }
    }
    if (ch != nullptr && ch->buf_addr != 0 && ch->buf_size > 1) {
      std::string e2;
      std::uint8_t raw[8] = {0};
      if (read_mem_bytes(ch->wroff_addr, raw, 4, e2) &&
          read_mem_bytes(ch->rdoff_addr, raw + 4, 4, e2)) {
        const auto rdle = [](const std::uint8_t* p) {
          return static_cast<std::uint32_t>(p[0]) |
                 (static_cast<std::uint32_t>(p[1]) << 8) |
                 (static_cast<std::uint32_t>(p[2]) << 16) |
                 (static_cast<std::uint32_t>(p[3]) << 24);
        };
        const std::uint32_t wr = rdle(raw);
        const std::uint32_t rd = rdle(raw + 4);
        if (wr < ch->buf_size && rd < ch->buf_size && wr != rd) {
          const std::uint32_t avail =
              (wr > rd) ? (wr - rd) : (ch->buf_size - rd + wr);
          int n = static_cast<int>(avail);
          if (n > cap) n = cap;
          if (n > 0) {
            const std::uint32_t first =
                (static_cast<std::uint32_t>(n) < ch->buf_size - rd)
                    ? static_cast<std::uint32_t>(n)
                    : (ch->buf_size - rd);
            bool ok = read_mem_bytes(ch->buf_addr + rd, reinterpret_cast<std::uint8_t*>(buf),
                                     static_cast<int>(first), e2);
            if (ok && static_cast<std::uint32_t>(n) > first) {
              ok = read_mem_bytes(ch->buf_addr,
                                  reinterpret_cast<std::uint8_t*>(buf) + first,
                                  n - static_cast<int>(first), e2);
            }
            if (ok) {
              const std::uint32_t new_rd =
                  (rd + static_cast<std::uint32_t>(n)) % ch->buf_size;
              const std::uint8_t le[4] = {
                  static_cast<std::uint8_t>(new_rd & 0xFFu),
                  static_cast<std::uint8_t>((new_rd >> 8) & 0xFFu),
                  static_cast<std::uint8_t>((new_rd >> 16) & 0xFFu),
                  static_cast<std::uint8_t>((new_rd >> 24) & 0xFFu)};
              fn_write_mem_(ch->rdoff_addr, 4, le);
              return n;
            }
          }
        }
      }
    }
  }
  if (fn_rtt_read_ == nullptr) return -1;
  return fn_rtt_read_(channel, buf, cap);
}

int JLinkDrv::rtt_write(std::uint32_t channel, const char* buf, int len) {
  std::lock_guard<std::recursive_mutex> lock(mu_);
  if (fn_rtt_write_ == nullptr || buf == nullptr || len <= 0) return -1;
  return fn_rtt_write_(channel, buf, len);
}

void JLinkDrv::set_rtt_scan_range(std::uint32_t begin, std::uint32_t end) {
  // 显式范围优先：清掉默认的三段，只扫用户给的那一段。
  rtt_scan_ranges_.clear();
  if (end <= begin || (end - begin) > (16u << 20)) {
    return;  // 只接受合理窗口，避免误配置把 4GB 都扫一遍
  }
  rtt_scan_begin_ = begin;
  rtt_scan_end_ = end;
}

// SEGGER_RTT_CB 在 32 位目标上的布局（arm-none-eabi / RTT v6~v7）：
//   0   char acID[16]          "SEGGER RTT"
//   16  int  MaxNumUpBuffers
//   20  int  MaxNumDownBuffers
//   24  aUp[n]    每个 24 字节：sName,pBuffer,SizeOfBuffer,RdOff,WrOff,Flags
//   ..  aDown[n]  同上
// 64 位目标布局不同，这里只处理 MCU（32 位）的情况，并做严格边界校验。
namespace {
constexpr std::uint32_t kRttBufDescSize = 24;
constexpr std::uint32_t kRttMaxChannels = 16;

std::uint32_t rd32(const std::uint8_t* p) {
  return static_cast<std::uint32_t>(p[0]) | (static_cast<std::uint32_t>(p[1]) << 8) |
         (static_cast<std::uint32_t>(p[2]) << 16) | (static_cast<std::uint32_t>(p[3]) << 24);
}
}  // namespace


bool JLinkDrv::rtt_scan_channels(std::vector<RttChannel>& out, std::string& err) {
  out.clear();
  if (fake_rtt_enabled()) {
    RttChannel a;
    a.index = 0;
    a.name = "Terminal";
    a.up_size = 1024;
    a.down_size = 16;
    out.push_back(a);
    RttChannel b;
    b.index = 1;
    b.name = "Telemetry";
    b.up_size = 512;
    b.down_size = 0;
    out.push_back(b);
    return true;
  }
  if (!open_.load()) {
    err = "not connected";
    return false;
  }

  // 1) 在 RAM 里找 "SEGGER RTT" 魔数。
  //    扫描范围默认覆盖三条常见 RAM：DTCM/SRAM(0x20000000)、
  //    H7 的 AXI SRAM(0x24000000)、H7 的 D2 SRAM1-3(0x30000000)。
  //    只扫用户显式设置的那一段的话，H7 上把 RTT 放在 AXI 就永远找不到。
  const std::uint8_t magic[10] = {'S', 'E', 'G', 'G', 'E', 'R', ' ', 'R', 'T', 'T'};
  constexpr int kBlock = 4096;
  std::vector<std::uint8_t> block(kBlock + 16);
  std::string read_err;
  std::uint32_t found = 0;
  if (rtt_scan_ranges_.empty()) {
    rtt_scan_ranges_.push_back({rtt_scan_begin_, rtt_scan_end_});
  }
  for (const auto& range : rtt_scan_ranges_) {
    const std::uint32_t rbegin = range.first;
    const std::uint32_t rend = range.second;
    for (std::uint32_t addr = rbegin; addr < rend; addr += kBlock) {
      const int n = static_cast<int>(
          std::min<std::uint32_t>(kBlock + 16, rend - addr));
      if (!read_mem_bytes(addr, block.data(), n, read_err)) {
        // 读到空洞（比如 SRAM 之外）就跳过，不整体失败
        continue;
      }
      for (int i = 0; i + 10 <= n; ++i) {
        if (std::memcmp(block.data() + i, magic, sizeof(magic)) == 0) {
          found = addr + static_cast<std::uint32_t>(i);
          break;
        }
      }
      if (found != 0) break;
    }
    if (found != 0) break;
  }
  if (found == 0) {
    err = "没有在 RAM 里找到 SEGGER RTT 控制块（扫描窗口 " + hex32(rtt_scan_begin_) +
          " .. " + hex32(rtt_scan_end_) + "）";
    return false;
  }

  // 2) 读出控制块头部 + 两组缓冲区描述符。
  std::uint8_t cb[24 + 2 * kRttMaxChannels * kRttBufDescSize];
  const int head_len = 24;
  // J-Link 的 RTT 终端只在自己那一段固定范围里找控制块，H7 的 AXI SRAM
  // (0x24000000) 不在其中 —— 之前「通道找到了却没有数据」就是这个原因。
  // START 命令可以带配置结构（Offset = 控制块地址，Size = 搜索窗口），
  // 这是把终端重新绑定到任意地址的正规做法；失败再退回 SetRTTAddr。
  if (fn_rtt_ctl_ != nullptr) {
    fn_rtt_ctl_(1, nullptr);
    struct RttRegion {
      std::uint32_t offset;
      std::uint32_t size;
    } region{found, 0x1000u};
    int rc = fn_rtt_ctl_(0, &region);
    if (rc < 0 && fn_exec_ != nullptr) {
      char cmd[64];
      std::snprintf(cmd, sizeof(cmd), "SetRTTAddr 0x%08X", found);
      fn_exec_(cmd, nullptr, 0);
      rc = fn_rtt_ctl_(0, nullptr);
    }
    rtt_start_rc_ = rc;
  }

  if (!read_mem_bytes(found, cb, head_len, err)) {
    err = "读 RTT 控制块失败 @" + hex32(found);
    return false;
  }
  const std::uint32_t num_up = rd32(cb + 16);
  const std::uint32_t num_down = rd32(cb + 20);
  if (num_up == 0 || num_up > kRttMaxChannels || num_down > kRttMaxChannels) {
    err = "RTT 控制块内容不合理 (up=" + std::to_string(num_up) +
          ", down=" + std::to_string(num_down) + ")";
    return false;
  }
  const std::uint32_t total = 24 + (num_up + num_down) * kRttBufDescSize;
  if (!read_mem_bytes(found, cb, static_cast<int>(total), err)) {
    err = "读 RTT 通道描述符失败 @" + hex32(found);
    return false;
  }

  for (std::uint32_t i = 0; i < num_up; ++i) {
    const std::uint8_t* d = cb + 24 + i * kRttBufDescSize;
    RttChannel ch;
    ch.index = static_cast<int>(i);
    ch.up_addr = rd32(d + 4);
    ch.up_size = rd32(d + 8);
    const std::uint32_t name_ptr = rd32(d + 0);
    if (name_ptr != 0) {
      char name[40] = {0};
      std::string name_err;
      if (read_mem_bytes(name_ptr, reinterpret_cast<std::uint8_t*>(name),
                         static_cast<int>(sizeof(name) - 1), name_err)) {
        std::string s;
        for (char c : name) {
          if (c == '\0') break;
          s.push_back((c >= 0x20 && c < 0x7f) ? c : '?');
        }
        ch.name = s;
      }
    }
    if (ch.up_size == 0) continue;  // 没配缓冲区的通道固件里用不到
    // 自读 RTT 需要：缓冲区地址/大小 + WrOff/RdOff 的地址（描述符各字段跟在后面）
    ch.buf_addr = ch.up_addr;
    ch.buf_size = ch.up_size;
    ch.wroff_addr = found + 24 + i * kRttBufDescSize + 12;
    ch.rdoff_addr = found + 24 + i * kRttBufDescSize + 16;
    out.push_back(ch);
  }
  rtt_chans_ = out;

  const std::uint32_t down_base = 24 + num_up * kRttBufDescSize;
  for (std::uint32_t i = 0; i < num_down; ++i) {
    const std::uint8_t* d = cb + down_base + i * kRttBufDescSize;
    const std::uint32_t addr = rd32(d + 4);
    const std::uint32_t size = rd32(d + 8);
    for (RttChannel& ch : out) {
      if (ch.index == static_cast<int>(i) && size != 0) {
        ch.down_addr = addr;
        ch.down_size = size;
        break;
      }
    }
  }

  if (out.empty()) {
    err = "RTT 控制块里没有可用的上行通道";
    return false;
  }
  err.clear();
  return true;
}

}  // namespace md
