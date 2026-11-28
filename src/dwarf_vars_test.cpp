// dwarf_vars_test.cpp —— 临时验证入口（保留在仓库里，供 CMake 加一个可执行目标）。
//
// 用法：
//   dwarf_vars_test.exe <elf>            输出 TSV（name\t0xADDR\tsize\tkind\tsource），
//                                        与 scripts/elf_dwarf_vars.py 的输出逐行可比；
//   dwarf_vars_test.exe <elf> --verbose  额外把条数与耗时打印到 stderr。
//
// 注意：stdout 只放 TSV 数据，方便直接 diff；诊断信息一律走 stderr。
#include "dwarf_vars.hpp"

#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "用法: %s <elf 文件> [--verbose]\n", argv[0]);
        return 2;
    }
    const bool verbose = (argc > 2 && std::strcmp(argv[2], "--verbose") == 0);
    const std::filesystem::path elf = argv[1];

    std::vector<md::DwarfVar> vars;
    std::string err;
    const auto start = std::chrono::steady_clock::now();
    const bool ok = md::load_dwarf_variables(elf, vars, err);
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                             std::chrono::steady_clock::now() - start)
                             .count();

    if (!ok) {
        std::fprintf(stderr, "解析失败: %s\n", err.c_str());
        return 1;
    }

    for (const md::DwarfVar& v : vars) {
        // DwarfVar.kind 是单字符，Python 版输出的是单词，这里按同样的规则还原，
        // 保证与 scripts/elf_dwarf_vars.py 的 TSV 可以直接 diff。
        const char* kind =
            (v.kind == 'f') ? "float" : (v.kind == 'u') ? "uint" : "int";
        // 显式转 unsigned：在 arm-none-eabi 上 uint32_t 是 unsigned long，
        // 直接用 %u/%X 会触发 -Wformat。
        std::printf("%s\t0x%08X\t%u\t%s\t%s\n", v.name.c_str(),
                    static_cast<unsigned>(v.address), static_cast<unsigned>(v.size), kind,
                    v.source.c_str());
    }

    if (verbose) {
        std::fprintf(stderr, "count=%zu elapsed=%lld ms\n", vars.size(),
                     static_cast<long long>(elapsed));
    }
    return 0;
}
