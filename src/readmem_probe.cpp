/** Quick J-Link RAM read check. Run from repo root after flash:
 *  LD_LIBRARY_PATH=/opt/SEGGER/JLink ./tool/build/readmem_probe
 */
#include <dlfcn.h>

#include <cstdint>
#include <cstdio>
#include <cstring>

using FnMem = int (*)(std::uint32_t, std::uint32_t, void*, char*);
using FnMemU32 = int (*)(std::uint32_t, std::uint32_t, void*, void*);
using FnEx = int (*)(std::uint32_t, int, std::uint8_t*, int);

int main() {
  void* lib = dlopen("/opt/SEGGER/JLink/libjlinkarm.so", RTLD_LAZY);
  if (!lib) {
    std::fprintf(stderr, "dlopen failed\n");
    return 1;
  }
  auto open = (int (*)())dlsym(lib, "JLINKARM_Open");
  auto exec = (int (*)(const char*, int*, char*, int))dlsym(lib, "JLINKARM_ExecCommand");
  auto read = (FnMem)dlsym(lib, "JLINKARM_ReadMem");
  auto read_u32 = (FnMemU32)dlsym(lib, "JLINKARM_ReadMemU32");
  auto read_ex = (FnEx)dlsym(lib, "JLINKARM_ReadMemEx");
  auto tif = (int (*)(int))dlsym(lib, "JLINKARM_TIF_Select");

  open();
  tif(1);
  exec("Device = STM32G474CE", nullptr, nullptr, 0);
  exec("Speed 4000", nullptr, nullptr, 0);
  exec("connect", nullptr, nullptr, 0);
  exec("g", nullptr, nullptr, 0);

  constexpr std::uint32_t kMotor = 0x200004E0u;
  constexpr std::uint32_t kIq = 0x200004F4u;

  std::uint8_t buf[4]{};
  char st[256]{};

  std::printf("motor @ 0x%08X\n", kMotor);
  if (read) {
    std::memset(buf, 0, sizeof(buf));
    const int rc = read(kIq, 4, buf, st);
    float iq = 0.0f;
    std::memcpy(&iq, buf, 4);
    std::printf("  ReadMem Iq: rc=%d val=%g status=%s\n", rc, static_cast<double>(iq),
                st);
  }
  if (read_u32) {
    std::uint32_t word = 0;
    std::uint8_t status = 0;
    const int n = read_u32(kIq, 1, &word, &status);
    float iq = 0.0f;
    std::memcpy(&iq, &word, 4);
    std::printf("  ReadMemU32 Iq: n=%d val=%g status=%u\n", n, static_cast<double>(iq),
                status);
  }
  if (read_ex) {
    std::memset(buf, 0, sizeof(buf));
    const int n = read_ex(kIq, 4, buf, 0);
    float iq = 0.0f;
    std::memcpy(&iq, buf, 4);
    std::printf("  ReadMemEx(0) Iq: n=%d val=%g\n", n, static_cast<double>(iq));
    std::memset(buf, 0, sizeof(buf));
    const int n8 = read_ex(kIq, 4, buf, 1);
    std::memcpy(&iq, buf, 4);
    std::printf("  ReadMemEx(1) Iq: n=%d val=%g\n", n8, static_cast<double>(iq));
  }

  dlclose(lib);
  return 0;
}
