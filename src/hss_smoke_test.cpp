/** Headless HSS + RTT smoke test. Run from repo root: ./hss_smoke_test build/Release/x1.elf */
#include <chrono>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "elf_scope.hpp"
#include "hss_sampler.hpp"
#include "jlink_drv.hpp"
#include "scope_ring.hpp"

int main(int argc, char** argv) {
  const char* elf_path = (argc > 1) ? argv[1] : "build/Release/x1.elf";

  md::JLinkDrv jlink;
  // ScopeRing 内联 24 x 16384 个 float（约 1.5 MB），放栈上在 Windows 默认 1 MB
  // 栈上会直接 overflow，必须走堆。
  auto ring_owner = std::make_unique<md::ScopeRing>();
  md::ScopeRing& ring = *ring_owner;
  std::string err;

  std::puts("load");
  fflush(stdout);
  if (!jlink.load(err)) {
    std::fprintf(stderr, "load: %s\n", err.c_str());
    return 1;
  }
  std::puts("open");
  fflush(stdout);
  if (!jlink.open(err)) {
    std::fprintf(stderr, "open: %s\n", err.c_str());
    return 1;
  }
  std::puts("connect");
  fflush(stdout);
  if (!jlink.connect_swd("STM32G474CE", 4000, err)) {
    std::fprintf(stderr, "connect: %s\n", err.c_str());
    return 1;
  }

  std::vector<md::ElfScopeSymbol> symbols;
  std::puts("elf");
  fflush(stdout);
  if (!md::load_elf_scope_symbols(elf_path, symbols, err)) {
    std::fprintf(stderr, "elf: %s\n", err.c_str());
    return 1;
  }
  std::printf("symbols: %zu\n", symbols.size());

  std::vector<md::ScopeChannelDef> channels;
  for (const auto& sym : symbols) {
    if (sym.name.find("motor.MotorAlg.Iq") != std::string::npos ||
        sym.name.find("motor.MotorAlg.Id") != std::string::npos) {
      channels.push_back(md::symbol_to_channel(sym));
      if (channels.size() >= 4) {
        break;
      }
    }
  }
  if (channels.empty()) {
    std::fprintf(stderr, "no motor.MotorAlg channels in ELF\n");
    return 1;
  }

  std::puts("reset");
  jlink.reset_and_go(err);
  std::this_thread::sleep_for(std::chrono::milliseconds(200));

  md::HssReader reader(jlink, ring);
  reader.set_channels(channels);
  ring.set_channel_count(channels.size());

  std::puts("poll before rtt");
  fflush(stdout);
  if (!reader.poll()) {
    std::puts("first poll failed");
  } else {
    std::puts("first poll ok");
  }

  std::puts("rtt");
  jlink.rtt_start(err);

  for (int i = 0; i < 200; ++i) {
    reader.poll();
    char buf[256];
    const int n = jlink.rtt_read(0, buf, sizeof(buf) - 1);
    if (n > 0) {
      buf[n] = '\0';
      if (std::strstr(buf, "LWJ666") || std::strstr(buf, "inited")) {
        std::puts("RTT ok");
        break;
      }
    }
    std::this_thread::sleep_for(std::chrono::microseconds(500));
  }

  std::printf("HSS ok=%llu drop=%llu ring=%zu\n",
              static_cast<unsigned long long>(reader.frames_ok()),
              static_cast<unsigned long long>(reader.frames_drop()), ring.count());

  jlink.rtt_stop(err);
  jlink.close();

  if (reader.frames_ok() < 50) {
    std::fprintf(stderr, "FAIL (%llu ok)\n",
                 static_cast<unsigned long long>(reader.frames_ok()));
    return 2;
  }
  std::puts("PASS");
  return 0;
}
