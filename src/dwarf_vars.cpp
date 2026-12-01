// DWARF 变量表解析：替代 Linux 上的 scripts/elf_dwarf_vars.py。
//
// 直接读取 ELF 的 .debug_info / .debug_abbrev / .debug_str / .debug_line_str /
// .debug_str_offsets / .debug_addr 段，不调用 readelf、python 或第三方库。
// 语义与参考实现一一对应：
//   * 只保留地址在 [RAM_LO, RAM_HI) 内的变量；
//   * 结构体成员按 "父.字段" 递归展开（最多 12 层），数组/指针不展开也不输出；
//   * 只输出 1/2/4 字节的标量；
//   * 源文件取变量所属 CU 的 DW_AT_name，再按 normalize_source_path 归一化；
//   * 结果按 (source 小写, name 小写) 稳定排序。
//
// 所有读取都做越界检查：坏 ELF 只会返回 false + err，不会崩溃。
#include "dwarf_vars.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace md {
namespace {

// ---------------------------------------------------------------------------
// 与 Python 参考实现对应的常量
// ---------------------------------------------------------------------------
// RAM 窗口要和 elf_scope.cpp 保持一致：原来的 0x20000000..0x20100000 只覆盖
// F4/G4 的 SRAM，H7 的全局量在 AXI(0x24000000)/D2/D3，会被整体丢掉，结果 DWARF
// 一条都出不来，elf_scope 退回 symtab（没有类型信息 -> 所有 4 字节变量当 int）。
struct RamWin { std::uint32_t lo; std::uint32_t hi; };
constexpr RamWin kRamWins[] = {
    {0x20000000u, 0x20100000u},  // F4/G4 SRAM + H7 DTCM
    {0x24000000u, 0x24090000u},  // H7 AXI SRAM
    {0x30000000u, 0x30048000u},  // H7 D2 SRAM
    {0x38000000u, 0x38010000u},  // H7 D3 SRAM
};
bool in_ram_window(std::uint32_t a) {
    for (const RamWin& w : kRamWins) {
        if (a >= w.lo && a < w.hi) return true;
    }
    return false;
}
constexpr int kMaxStructDepth = 12;           // MAX_STRUCT_DEPTH
constexpr int kMaxTypeDepth = 16;             // resolve_type 的递归上限

// ---------------------------------------------------------------------------
// DWARF 编码常量（只列本模块用到的值）
// ---------------------------------------------------------------------------
// DW_TAG_*
constexpr std::uint32_t kTagArrayType = 0x01;
constexpr std::uint32_t kTagClassType = 0x02;
constexpr std::uint32_t kTagEnumerationType = 0x04;
constexpr std::uint32_t kTagMember = 0x0d;
constexpr std::uint32_t kTagPointerType = 0x0f;
constexpr std::uint32_t kTagCompileUnit = 0x11;
constexpr std::uint32_t kTagStructureType = 0x13;
constexpr std::uint32_t kTagTypedef = 0x16;
constexpr std::uint32_t kTagBaseType = 0x24;
constexpr std::uint32_t kTagConstType = 0x26;
constexpr std::uint32_t kTagVariable = 0x34;
constexpr std::uint32_t kTagVolatileType = 0x35;

// DW_AT_*
constexpr std::uint64_t kAtLocation = 0x02;
constexpr std::uint64_t kAtName = 0x03;
constexpr std::uint64_t kAtByteSize = 0x0b;
constexpr std::uint64_t kAtDataMemberLocation = 0x38;
constexpr std::uint64_t kAtDeclaration = 0x3c;
constexpr std::uint64_t kAtEncoding = 0x3e;
constexpr std::uint64_t kAtSpecification = 0x47;
constexpr std::uint64_t kAtType = 0x49;
constexpr std::uint64_t kAtStrOffsetsBase = 0x72;
constexpr std::uint64_t kAtAddrBase = 0x73;

// DW_FORM_*
constexpr std::uint64_t kFormAddr = 0x01;
constexpr std::uint64_t kFormBlock2 = 0x03;
constexpr std::uint64_t kFormBlock4 = 0x04;
constexpr std::uint64_t kFormData2 = 0x05;
constexpr std::uint64_t kFormData4 = 0x06;
constexpr std::uint64_t kFormData8 = 0x07;
constexpr std::uint64_t kFormString = 0x08;
constexpr std::uint64_t kFormBlock = 0x09;
constexpr std::uint64_t kFormBlock1 = 0x0a;
constexpr std::uint64_t kFormData1 = 0x0b;
constexpr std::uint64_t kFormFlag = 0x0c;
constexpr std::uint64_t kFormSdata = 0x0d;
constexpr std::uint64_t kFormStrp = 0x0e;
constexpr std::uint64_t kFormUdata = 0x0f;
constexpr std::uint64_t kFormRefAddr = 0x10;
constexpr std::uint64_t kFormRef1 = 0x11;
constexpr std::uint64_t kFormRef2 = 0x12;
constexpr std::uint64_t kFormRef4 = 0x13;
constexpr std::uint64_t kFormRef8 = 0x14;
constexpr std::uint64_t kFormRefUdata = 0x15;
constexpr std::uint64_t kFormIndirect = 0x16;
constexpr std::uint64_t kFormSecOffset = 0x17;
constexpr std::uint64_t kFormExprloc = 0x18;
constexpr std::uint64_t kFormFlagPresent = 0x19;
constexpr std::uint64_t kFormStrx = 0x1a;
constexpr std::uint64_t kFormAddrx = 0x1b;
constexpr std::uint64_t kFormRefSup4 = 0x1c;
constexpr std::uint64_t kFormStrpSup = 0x1d;
constexpr std::uint64_t kFormData16 = 0x1e;
constexpr std::uint64_t kFormLineStrp = 0x1f;
constexpr std::uint64_t kFormRefSig8 = 0x20;
constexpr std::uint64_t kFormImplicitConst = 0x21;
constexpr std::uint64_t kFormLoclistx = 0x22;
constexpr std::uint64_t kFormRnglistx = 0x23;
constexpr std::uint64_t kFormRefSup8 = 0x24;
constexpr std::uint64_t kFormStrx1 = 0x25;
constexpr std::uint64_t kFormStrx2 = 0x26;
constexpr std::uint64_t kFormStrx3 = 0x27;
constexpr std::uint64_t kFormStrx4 = 0x28;
constexpr std::uint64_t kFormAddrx1 = 0x29;
constexpr std::uint64_t kFormAddrx2 = 0x2a;
constexpr std::uint64_t kFormAddrx3 = 0x2b;
constexpr std::uint64_t kFormAddrx4 = 0x2c;

// DW_UT_*（DWARF5 单元头）
constexpr std::uint8_t kUtCompile = 0x01;
constexpr std::uint8_t kUtType = 0x02;
constexpr std::uint8_t kUtSkeleton = 0x04;
constexpr std::uint8_t kUtSplitCompile = 0x05;
constexpr std::uint8_t kUtSplitType = 0x06;

// DW_OP_*（位置/成员偏移表达式）
constexpr std::uint8_t kOpAddr = 0x03;
constexpr std::uint8_t kOpConst1u = 0x08;
constexpr std::uint8_t kOpConst1s = 0x09;
constexpr std::uint8_t kOpConst2u = 0x0a;
constexpr std::uint8_t kOpConst2s = 0x0b;
constexpr std::uint8_t kOpConst4u = 0x0c;
constexpr std::uint8_t kOpConst4s = 0x0d;
constexpr std::uint8_t kOpConst8u = 0x0e;
constexpr std::uint8_t kOpConst8s = 0x0f;
constexpr std::uint8_t kOpConstu = 0x10;
constexpr std::uint8_t kOpConsts = 0x11;
constexpr std::uint8_t kOpDup = 0x12;
constexpr std::uint8_t kOpDrop = 0x13;
constexpr std::uint8_t kOpOver = 0x14;
constexpr std::uint8_t kOpSwap = 0x16;
constexpr std::uint8_t kOpPlus = 0x22;
constexpr std::uint8_t kOpPlusUconst = 0x23;
constexpr std::uint8_t kOpShl = 0x24;
constexpr std::uint8_t kOpShr = 0x25;
constexpr std::uint8_t kOpShra = 0x26;
constexpr std::uint8_t kOpAddrx = 0xa1;       // DWARF5：地址索引
constexpr std::uint8_t kOpGnuAddrIndex = 0xfb; // GCC 的 DW_OP_GNU_addr_index

// ELF 相关
constexpr std::uint32_t kShtNobits = 8;
constexpr std::uint32_t kShtStrtab = 3;
constexpr std::uint32_t kShfCompressed = 0x800;

// ---------------------------------------------------------------------------
// 基础工具
// ---------------------------------------------------------------------------
class ParseError : public std::runtime_error {
public:
    explicit ParseError(const std::string& msg) : std::runtime_error(msg) {}
};

std::string hex(std::uint64_t value) {
    char buf[32];
    std::snprintf(buf, sizeof(buf), "0x%llX", static_cast<unsigned long long>(value));
    return std::string(buf);
}

// 从内存里按小端读 n 个字节（n <= 8）。
std::uint64_t read_le(const std::uint8_t* p, unsigned n) {
    std::uint64_t v = 0;
    for (unsigned i = 0; i < n; ++i) {
        v |= static_cast<std::uint64_t>(p[i]) << (8u * i);
    }
    return v;
}

// 边界安全的字节流读取器；任何越界都抛 ParseError（由最外层统一转成 err）。
class Reader {
public:
    Reader(const std::uint8_t* data, std::size_t size, std::size_t pos, const char* section)
        : data_(data), size_(size), pos_(pos), section_(section) {
        if (pos_ > size_) {
            throw ParseError(std::string(section_) + " 起始偏移越界: " + hex(pos_));
        }
    }

    std::size_t pos() const { return pos_; }
    std::size_t remaining() const { return size_ - pos_; }

    void seek(std::size_t pos) {
        if (pos > size_) {
            throw ParseError(std::string(section_) + " 定位越界: " + hex(pos));
        }
        pos_ = pos;
    }

    const std::uint8_t* cursor() const { return data_ + pos_; }

    void skip(std::uint64_t n) {
        if (n > remaining()) {
            throw ParseError(std::string(section_) + " 跳过字节越界: " + hex(pos_));
        }
        pos_ += static_cast<std::size_t>(n);
    }

    std::uint8_t u8() {
        require(1);
        return data_[pos_++];
    }

    std::uint16_t u16() {
        require(2);
        const std::uint8_t* p = data_ + pos_;
        pos_ += 2;
        return static_cast<std::uint16_t>(read_le(p, 2));
    }

    std::uint32_t u24() {
        // DW_FORM_strx3 / DW_FORM_addrx3 是 3 字节索引。
        require(3);
        const std::uint8_t* p = data_ + pos_;
        pos_ += 3;
        return static_cast<std::uint32_t>(read_le(p, 3));
    }

    std::uint32_t u32() {
        require(4);
        const std::uint8_t* p = data_ + pos_;
        pos_ += 4;
        return static_cast<std::uint32_t>(read_le(p, 4));
    }

    std::uint64_t u64() {
        require(8);
        const std::uint8_t* p = data_ + pos_;
        pos_ += 8;
        return read_le(p, 8);
    }

    // LEB128 无符号变长整数（DWARF 的 udata / 各 *x 形式都用它）。
    std::uint64_t uleb() {
        std::uint64_t value = 0;
        unsigned shift = 0;
        for (;;) {
            const std::uint8_t b = u8();
            if (shift < 64) {
                value |= static_cast<std::uint64_t>(b & 0x7f) << shift;
            }
            if ((b & 0x80) == 0) return value;
            shift += 7;
            if (shift >= 70) {
                throw ParseError(std::string(section_) + " ULEB128 过长: " + hex(pos_));
            }
        }
    }

    // LEB128 有符号变长整数（sdata / implicit_const）。
    std::int64_t sleb() {
        std::int64_t value = 0;
        unsigned shift = 0;
        std::uint8_t b = 0;
        for (;;) {
            b = u8();
            if (shift < 64) {
                value |= static_cast<std::int64_t>(b & 0x7f) << shift;
            }
            shift += 7;
            if ((b & 0x80) == 0) break;
            if (shift >= 70) {
                throw ParseError(std::string(section_) + " SLEB128 过长: " + hex(pos_));
            }
        }
        if (shift < 64 && (b & 0x40) != 0) {
            value |= -(static_cast<std::int64_t>(1) << shift);
        }
        return value;
    }

    // 读取以 NUL 结尾的字符串（DW_FORM_string 的内联字符串）。
    std::string cstr() {
        const std::uint8_t* start = data_ + pos_;
        const void* nul = std::memchr(start, 0, remaining());
        if (nul == nullptr) {
            throw ParseError(std::string(section_) + " 字符串缺少结尾 NUL: " + hex(pos_));
        }
        const std::size_t len =
            static_cast<std::size_t>(static_cast<const std::uint8_t*>(nul) - start);
        std::string out(reinterpret_cast<const char*>(start), len);
        pos_ += len + 1;
        return out;
    }

private:
    void require(std::size_t n) const {
        if (n > size_ - pos_) {
            throw ParseError(std::string(section_) + " 读取越界（偏移 " + hex(pos_) +
                             "，需要 " + std::to_string(n) + " 字节）");
        }
    }

    const std::uint8_t* data_;
    std::size_t size_;
    std::size_t pos_;
    const char* section_;
};

// 调试段视图；段不存在时 data == nullptr。
struct SectionView {
    const std::uint8_t* data = nullptr;
    std::size_t size = 0;
};

std::string string_at(const SectionView& sec, std::uint64_t offset, const char* section) {
    if (sec.data == nullptr) {
        throw ParseError(std::string("缺少 ") + section + " 段");
    }
    if (offset >= sec.size) {
        throw ParseError(std::string(section) + " 字符串偏移越界: " + hex(offset));
    }
    const char* begin = reinterpret_cast<const char*>(sec.data + offset);
    const void* nul = std::memchr(begin, 0, sec.size - static_cast<std::size_t>(offset));
    if (nul == nullptr) {
        throw ParseError(std::string(section) + " 字符串未以 NUL 结尾: " + hex(offset));
    }
    return std::string(begin,
                       static_cast<std::size_t>(static_cast<const char*>(nul) - begin));
}

// ---------------------------------------------------------------------------
// ELF 文件：只解析节头表，找到需要的调试段
// ---------------------------------------------------------------------------
struct ElfSection {
    std::string name;
    std::uint32_t type = 0;
    std::uint64_t flags = 0;
    std::uint64_t offset = 0;
    std::uint64_t size = 0;
};

class ElfImage {
public:
    explicit ElfImage(std::vector<std::uint8_t> bytes) : bytes_(std::move(bytes)) { parse(); }

    const std::vector<std::uint8_t>& bytes() const { return bytes_; }

    const ElfSection* find(const char* name) const {
        for (const ElfSection& sec : sections_) {
            if (sec.name == name) return &sec;
        }
        return nullptr;
    }

    SectionView view(const char* name) const {
        SectionView out;
        const ElfSection* sec = find(name);
        if (sec == nullptr || sec->size == 0) return out;
        if (sec->flags == kShfCompressed) {
            throw ParseError(std::string("调试段 ") + name + " 被压缩（SHF_COMPRESSED），" +
                             "请先用 objcopy --decompress-debug-sections 处理");
        }
        out.data = bytes_.data() + sec->offset;
        out.size = static_cast<std::size_t>(sec->size);
        return out;
    }

private:
    struct RawSection {
        std::uint32_t name = 0;
        std::uint32_t type = 0;
        std::uint64_t flags = 0;
        std::uint64_t offset = 0;
        std::uint64_t size = 0;
        std::uint32_t link = 0;
    };

    // 读第 index 个节头。ELF32 的 sh_* 字段偏移见下；ELF64 只是宽度不同。
    RawSection raw_section(std::uint32_t index) const {
        const std::uint64_t base = shoff_ + static_cast<std::uint64_t>(index) * shentsize_;
        if (base > bytes_.size() || bytes_.size() - base < shentsize_) {
            throw ParseError("节头表越界（索引 " + std::to_string(index) + "）");
        }
        Reader r(bytes_.data() + base, bytes_.size() - static_cast<std::size_t>(base), 0,
                 "节头表");
        RawSection s;
        s.name = r.u32();
        s.type = r.u32();
        if (is64_) {
            // ELF64: sh_flags@8 sh_addr@16 sh_offset@24 sh_size@32 sh_link@40
            r.seek(8);
            s.flags = r.u64();
            r.seek(24);
            s.offset = r.u64();
            s.size = r.u64();
            r.seek(40);
            s.link = r.u32();
        } else {
            // ELF32: sh_flags@8 sh_addr@12 sh_offset@16 sh_size@20 sh_link@24
            r.seek(8);
            s.flags = r.u32();
            r.seek(16);
            s.offset = r.u32();
            s.size = r.u32();
            r.seek(24);
            s.link = r.u32();
        }
        return s;
    }

    void parse() {
        if (bytes_.size() < 16) {
            throw ParseError("文件太小（" + std::to_string(bytes_.size()) +
                             " 字节），不是有效的 ELF");
        }
        if (bytes_[0] != 0x7f || bytes_[1] != 'E' || bytes_[2] != 'L' || bytes_[3] != 'F') {
            throw ParseError("不是 ELF 文件：magic 不匹配");
        }
        const std::uint8_t elf_class = bytes_[4];
        const std::uint8_t elf_data = bytes_[5];
        if (elf_data != 1) {
            throw ParseError("只支持小端 ELF（EI_DATA=" + std::to_string(elf_data) + "）");
        }
        if (elf_class == 1) {
            is64_ = false;
        } else if (elf_class == 2) {
            is64_ = true;
        } else {
            throw ParseError("未知的 ELF 类别（EI_CLASS=" + std::to_string(elf_class) + "）");
        }

        Reader r(bytes_.data(), bytes_.size(), 0, "ELF 文件");
        std::uint16_t shentsize = 0;
        std::uint16_t shnum = 0;
        std::uint16_t shstrndx = 0;
        if (is64_) {
            r.seek(0x28);
            shoff_ = r.u64();
            r.seek(0x3a);
            shentsize = r.u16();
            r.seek(0x3c);
            shnum = r.u16();
            r.seek(0x3e);
            shstrndx = r.u16();
        } else {
            r.seek(0x20);
            shoff_ = r.u32();
            r.seek(0x2e);
            shentsize = r.u16();
            r.seek(0x30);
            shnum = r.u16();
            r.seek(0x32);
            shstrndx = r.u16();
        }

        const std::uint16_t min_entsize = is64_ ? 64 : 40;
        if (shoff_ == 0 || shentsize < min_entsize) {
            throw ParseError("ELF 缺少节头表（可能被 strip 过）");
        }
        shentsize_ = shentsize;

        // 扩展编号：e_shnum == 0 时真实节数在 0 号节的 sh_size 里，
        // e_shstrndx == SHN_XINDEX(0xFFFF) 时真实索引在 0 号节的 sh_link 里。
        const RawSection sec0 = raw_section(0);
        std::uint32_t count = shnum;
        if (count == 0) count = static_cast<std::uint32_t>(sec0.size);
        std::uint32_t strndx = shstrndx;
        if (strndx == 0xffffu) strndx = sec0.link;
        if (count == 0 || strndx >= count) {
            throw ParseError("ELF 节头表信息非法（节数 " + std::to_string(count) +
                             "，.shstrtab 索引 " + std::to_string(strndx) + "）");
        }

        std::vector<RawSection> raws(count);
        for (std::uint32_t i = 0; i < count; ++i) raws[i] = raw_section(i);

        const RawSection& strtab = raws[strndx];
        if (strtab.type != kShtStrtab || strtab.offset > bytes_.size() ||
            strtab.size > bytes_.size() - strtab.offset) {
            throw ParseError("ELF 的 .shstrtab 段非法");
        }
        const std::uint8_t* names = bytes_.data() + strtab.offset;

        sections_.reserve(count);
        for (std::uint32_t i = 0; i < count; ++i) {
            ElfSection sec;
            sec.type = raws[i].type;
            sec.flags = raws[i].flags;
            sec.offset = raws[i].offset;
            sec.size = raws[i].size;
            if (raws[i].name >= strtab.size) {
                throw ParseError("节名偏移越界（节索引 " + std::to_string(i) + "）");
            }
            const char* begin =
                reinterpret_cast<const char*>(names + raws[i].name);
            const void* nul =
                std::memchr(begin, 0, static_cast<std::size_t>(strtab.size - raws[i].name));
            if (nul == nullptr) {
                throw ParseError("节名未以 NUL 结尾（节索引 " + std::to_string(i) + "）");
            }
            sec.name.assign(
                begin, static_cast<std::size_t>(static_cast<const char*>(nul) - begin));
            // SHT_NOBITS（.bss 等）没有文件内容，不参与范围检查。
            if (sec.type != kShtNobits &&
                (sec.offset > bytes_.size() || sec.size > bytes_.size() - sec.offset)) {
                throw ParseError("节 " + sec.name + " 超出文件范围");
            }
            sections_.push_back(std::move(sec));
        }
    }

    std::vector<std::uint8_t> bytes_;
    std::vector<ElfSection> sections_;
    std::uint64_t shoff_ = 0;
    std::uint64_t shentsize_ = 0;
    bool is64_ = false;
};

// ---------------------------------------------------------------------------
// DWARF 数据结构
// ---------------------------------------------------------------------------
struct AbbrevAttr {
    std::uint64_t attr = 0;
    std::uint64_t form = 0;
    std::int64_t implicit_const = 0;
};

struct Abbrev {
    std::uint32_t tag = 0;
    bool children = false;
    std::vector<AbbrevAttr> attrs;
};

struct AttrData {
    bool has_name = false;
    std::string name;
    bool has_type = false;
    std::uint64_t type_off = 0;
    bool declaration = false;
    bool has_location = false;
    const std::uint8_t* location = nullptr; // 表达式字节（exprloc/block）
    std::size_t location_len = 0;
    bool has_spec = false;
    std::uint64_t spec_off = 0;
    bool has_member_offset = false;
    std::int64_t member_offset = 0;
    bool has_byte_size = false;
    std::uint32_t byte_size = 0;
    bool has_encoding = false;
    std::int64_t encoding = 0;
    bool has_str_offsets_base = false;
    std::uint64_t str_offsets_base = 0;
    bool has_addr_base = false;
    std::uint64_t addr_base = 0;
};

struct Die {
    std::uint64_t offset = 0; // 在 .debug_info 内的绝对偏移（也是 readelf 打印的值）
    std::uint32_t depth = 0;
    std::uint32_t tag = 0;
    std::uint32_t source_idx = 0;
    AttrData attrs;
};

struct CuContext {
    std::uint64_t unit_base = 0; // 单元头（unit_length 字段）的绝对偏移
    std::uint8_t addr_size = 4;
    std::uint8_t offset_size = 4; // 4 = DWARF32, 8 = DWARF64
    SectionView str;
    SectionView line_str;
    SectionView str_offsets;
    SectionView addr;
    std::uint64_t str_offsets_base = 0;
    std::uint64_t addr_base = 0;
};

struct FormValue {
    std::uint64_t u = 0;
    std::int64_t s = 0;
    bool is_signed = false;
    std::uint64_t form = 0; // DW_FORM_indirect 解析后的真实 form
    const std::uint8_t* blob = nullptr;
    std::size_t blob_len = 0;
    std::string text;
    bool has_text = false;
};

struct MemberInfo {
    std::string name;
    std::int64_t offset = 0;
    std::uint64_t type_off = 0;
};

enum class TypeKind { Unknown, Struct, Array, Pointer, Float, Int, Uint };

struct TypeInfo {
    TypeKind kind = TypeKind::Unknown;
    std::uint32_t size = 0;
    std::vector<MemberInfo> members;
};

// 地址宽度 2/4/8（ARM 上是 4）。
std::uint64_t read_address(Reader& r, std::uint8_t addr_size) {
    switch (addr_size) {
    case 2:
        return r.u16();
    case 4:
        return r.u32();
    case 8:
        return r.u64();
    default:
        throw ParseError("不支持的地址宽度 " + std::to_string(addr_size));
    }
}

bool is_ref_form(std::uint64_t form) {
    return form == kFormRef1 || form == kFormRef2 || form == kFormRef4 ||
           form == kFormRef8 || form == kFormRefUdata || form == kFormRefAddr;
}

// 把 CU 内的相对引用换算成 .debug_info 的绝对偏移；
// DW_FORM_ref_addr 本身就是绝对偏移（DWARF3 之后）。
std::uint64_t ref_to_offset(const FormValue& v, const CuContext& cu) {
    if (v.form == kFormRefAddr) return v.u;
    return cu.unit_base + v.u;
}

std::string ascii_lower(const std::string& in) {
    std::string out = in;
    for (char& c : out) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return out;
}

// 与 Python 的 normalize_source_path 保持一致。
std::string normalize_source_path(const std::string& raw) {
    std::string path;
    path.reserve(raw.size());
    for (char c : raw) path.push_back(c == '\\' ? '/' : c);

    // 对应 Python 的 path.strip()。
    std::size_t begin = 0;
    while (begin < path.size() &&
           std::isspace(static_cast<unsigned char>(path[begin])) != 0) {
        ++begin;
    }
    std::size_t end = path.size();
    while (end > begin &&
           std::isspace(static_cast<unsigned char>(path[end - 1])) != 0) {
        --end;
    }
    path = path.substr(begin, end - begin);
    if (path.empty()) return "";

    // readelf 里 CU 名形如 "(indirect string, offset: 0x...): D:/x/y.c"，
    // Python 的 attr_name() 取最后一个冒号之后的文本，于是 Windows 盘符 "D:" 会被
    // 一并截掉，随后才会命中 "path.startswith('/')" 的 basename 分支。这里照做。
    if (path.size() >= 2 && std::isalpha(static_cast<unsigned char>(path[0])) != 0 &&
        path[1] == ':') {
        path.erase(0, 2);
    }

    const std::string lower = ascii_lower(path);

    // /motorcore/ 大小写不敏感，其余分隔符大小写敏感（与 Python 相同）。
    const std::string marker = "/motorcore/";
    const std::size_t marker_pos = lower.find(marker);
    if (marker_pos != std::string::npos) {
        return path.substr(marker_pos + marker.size());
    }

    static const char* const kMarkers[] = {"/FOC/", "/Core/", "/others/", "/Drivers/"};
    for (const char* sep : kMarkers) {
        const std::size_t pos = path.find(sep);
        if (pos != std::string::npos) return path.substr(pos + 1);
    }

    if (path[0] == '/') {
        const std::size_t slash = path.find_last_of('/');
        if (slash == std::string::npos) return path;
        return path.substr(slash + 1);
    }
    return path;
}

// 求值 DW_AT_data_member_location 的表达式，支持常量与常见 DW_OP 运算。
// 常见形式：DW_OP_plus_uconst <n>；个别编译器用 DW_OP_const* + DW_OP_plus。
bool eval_member_offset(const std::uint8_t* expr, std::size_t len,
                        std::uint8_t addr_size, std::int64_t& out) {
    Reader r(expr, len, 0, "DW_AT_data_member_location");
    std::vector<std::int64_t> stack;
    while (r.remaining() != 0) {
        const std::uint8_t op = r.u8();
        std::int64_t rhs = 0;
        switch (op) {
        case kOpAddr:
            stack.push_back(static_cast<std::int64_t>(read_address(r, addr_size)));
            break;
        case kOpConst1u:
            stack.push_back(static_cast<std::int64_t>(r.u8()));
            break;
        case kOpConst1s:
            stack.push_back(static_cast<std::int8_t>(r.u8()));
            break;
        case kOpConst2u:
            stack.push_back(static_cast<std::int64_t>(r.u16()));
            break;
        case kOpConst2s:
            stack.push_back(static_cast<std::int16_t>(r.u16()));
            break;
        case kOpConst4u:
            stack.push_back(static_cast<std::int64_t>(r.u32()));
            break;
        case kOpConst4s:
            stack.push_back(static_cast<std::int32_t>(r.u32()));
            break;
        case kOpConst8u:
            stack.push_back(static_cast<std::int64_t>(r.u64()));
            break;
        case kOpConst8s:
            stack.push_back(static_cast<std::int64_t>(r.u64()));
            break;
        case kOpConstu:
            stack.push_back(static_cast<std::int64_t>(r.uleb()));
            break;
        case kOpConsts:
            stack.push_back(r.sleb());
            break;
        case kOpDup:
            if (stack.empty()) return false;
            stack.push_back(stack.back());
            break;
        case kOpDrop:
            if (stack.empty()) return false;
            stack.pop_back();
            break;
        case kOpOver:
            if (stack.size() < 2) return false;
            stack.push_back(stack[stack.size() - 2]);
            break;
        case kOpSwap:
            if (stack.size() < 2) return false;
            std::swap(stack[stack.size() - 1], stack[stack.size() - 2]);
            break;
        case kOpPlus:
            if (stack.size() < 2) return false;
            rhs = stack.back();
            stack.pop_back();
            stack.back() += rhs;
            break;
        case kOpPlusUconst:
            if (stack.empty()) return false;
            stack.back() += static_cast<std::int64_t>(r.uleb());
            break;
        case kOpShl:
        case kOpShr:
        case kOpShra:
            if (stack.size() < 2) return false;
            rhs = stack.back();
            stack.pop_back();
            if (op == kOpShl) {
                stack.back() = static_cast<std::int64_t>(
                    static_cast<std::uint64_t>(stack.back()) << (rhs & 63));
            } else if (op == kOpShr) {
                stack.back() = static_cast<std::int64_t>(
                    static_cast<std::uint64_t>(stack.back()) >> (rhs & 63));
            } else {
                stack.back() >>= (rhs & 63);
            }
            break;
        default:
            // 出现无法静态求值的运算（deref 等）时放弃该成员。
            return false;
        }
        if (stack.size() > 64) return false; // 防御异常表达式把栈撑爆
    }
    if (stack.size() != 1) return false;
    out = stack.back();
    return true;
}

// 解析 DW_AT_location 里的固定地址：DW_OP_addr，或 DWARF5 的 DW_OP_addrx。
bool parse_location_address(const std::uint8_t* expr, std::size_t len,
                            const CuContext& cu, std::uint32_t& address) {
    if (expr == nullptr || len == 0) return false;
    Reader r(expr, len, 0, "DW_AT_location");
    const std::uint8_t op = r.u8();
    if (op == kOpAddr) {
        address = static_cast<std::uint32_t>(read_address(r, cu.addr_size));
        return true;
    }
    if (op == kOpAddrx || op == kOpGnuAddrIndex) {
        const std::uint64_t index = r.uleb();
        if (cu.addr.data == nullptr) return false;
        const std::uint64_t offset = cu.addr_base + index * cu.addr_size;
        if (offset > cu.addr.size || cu.addr.size - offset < cu.addr_size) {
            return false;
        }
        address = static_cast<std::uint32_t>(
            read_le(cu.addr.data + offset, cu.addr_size));
        return true;
    }
    return false;
}

// ---------------------------------------------------------------------------
// DWARF 解析器
// ---------------------------------------------------------------------------
class DwarfParser {
public:
    explicit DwarfParser(const ElfImage& elf) : elf_(elf) {
        info_ = elf_.view(".debug_info");
        if (info_.data == nullptr) {
            if (elf_.find(".zdebug_info") != nullptr ||
                elf_.find(".debug_info.dwo") != nullptr) {
                throw ParseError("调试信息是压缩/分离格式（.zdebug_* 或 .dwo），暂不支持；"
                                 "请用 objcopy --decompress-debug-sections 处理");
            }
            throw ParseError("ELF 中没有 .debug_info 段（需要带 -g 编译，例如 -g2/-g3）");
        }
        abbrev_ = elf_.view(".debug_abbrev");
        if (abbrev_.data == nullptr) {
            throw ParseError("ELF 中没有 .debug_abbrev 段，DWARF 不完整");
        }
        str_ = elf_.view(".debug_str");
        line_str_ = elf_.view(".debug_line_str");
        str_offsets_ = elf_.view(".debug_str_offsets");
        addr_ = elf_.view(".debug_addr");
        sources_.push_back("globals");
        source_ids_.emplace("globals", 0);
    }

    std::vector<DwarfVar> run() {
        parse_units();
        return collect();
    }

private:
    struct Row {
        std::string name;
        std::uint32_t address = 0;
        std::uint32_t size = 0;
        char kind = 'i';
        std::string source;
        std::string key_source; // 小写，用于排序
        std::string key_name;
    };

    // ---- 单元解析 ---------------------------------------------------------
    void parse_units() {
        Reader r(info_.data, info_.size, 0, ".debug_info");
        while (r.remaining() >= 4) {
            const std::size_t unit_start = r.pos();
            const std::uint64_t unit_length = read_unit_length(unit_start);
            if (unit_length == 0) break; // 尾部对齐填充，不是真实单元
            const std::size_t len_field = (unit_length > 0xffffffffull) ? 12 : 4;
            const std::uint64_t next =
                static_cast<std::uint64_t>(unit_start) + len_field + unit_length;
            if (next > info_.size || next <= unit_start) {
                throw ParseError(".debug_info 单元长度越界: " + hex(unit_start));
            }
            parse_unit(unit_start);
            r.seek(static_cast<std::size_t>(next));
        }
    }

    // 读 unit_length 字段：0xffffffff 表示后面跟 8 字节 DWARF64 长度。
    std::uint64_t read_unit_length(std::size_t unit_start) const {
        Reader r(info_.data, info_.size, unit_start, ".debug_info");
        const std::uint32_t v = r.u32();
        if (v == 0xffffffffu) return r.u64();
        return v;
    }

    const std::unordered_map<std::uint64_t, Abbrev>& abbrev_table(std::uint64_t offset) {
        auto it = abbrev_cache_.find(offset);
        if (it != abbrev_cache_.end()) return it->second;

        Reader r(abbrev_.data, abbrev_.size, static_cast<std::size_t>(offset),
                 ".debug_abbrev");
        std::unordered_map<std::uint64_t, Abbrev> table;
        for (;;) {
            const std::uint64_t code = r.uleb();
            if (code == 0) break;
            Abbrev ab;
            ab.tag = static_cast<std::uint32_t>(r.uleb());
            ab.children = r.u8() != 0;
            for (;;) {
                const std::uint64_t attr = r.uleb();
                const std::uint64_t form = r.uleb();
                if (attr == 0 && form == 0) break;
                AbbrevAttr spec;
                spec.attr = attr;
                spec.form = form;
                if (form == kFormImplicitConst) spec.implicit_const = r.sleb();
                ab.attrs.push_back(spec);
            }
            table.emplace(code, std::move(ab));
        }
        return abbrev_cache_.emplace(offset, std::move(table)).first->second;
    }

    void parse_unit(std::size_t unit_start) {
        Reader r(info_.data, info_.size, unit_start, ".debug_info");
        std::uint64_t unit_length = r.u32();
        std::uint8_t offset_size = 4;
        if (unit_length == 0xffffffffu) { // DWARF64
            unit_length = r.u64();
            offset_size = 8;
        }
        if (unit_length == 0) return;
        const std::size_t body_start = r.pos();
        if (unit_length > info_.size - body_start) {
            throw ParseError(".debug_info 单元长度越界: " + hex(unit_start));
        }
        const std::size_t unit_end = body_start + static_cast<std::size_t>(unit_length);

        const std::uint16_t version = r.u16();
        if (version < 2 || version > 5) {
            throw ParseError("不支持的 DWARF 版本 " + std::to_string(version) +
                             "（单元 " + hex(unit_start) + "）");
        }

        std::uint8_t unit_type = kUtCompile;
        std::uint8_t addr_size = 4;
        std::uint64_t abbrev_offset = 0;
        if (version >= 5) {
            // DWARF5 单元头：version(2) unit_type(1) address_size(1) abbrev_offset(4/8)
            // 之后 type/skeleton 单元还各自带额外的 8/16 字节。
            unit_type = r.u8();
            addr_size = r.u8();
            abbrev_offset = (offset_size == 4) ? r.u32() : r.u64();
            if (unit_type == kUtType || unit_type == kUtSplitType) {
                r.skip(16); // type_signature(8) + type_offset(8)
            } else if (unit_type == kUtSkeleton || unit_type == kUtSplitCompile) {
                r.skip(8); // dwo_id
            }
        } else {
            abbrev_offset = (offset_size == 4) ? r.u32() : r.u64();
            addr_size = r.u8();
        }
        if (addr_size != 2 && addr_size != 4 && addr_size != 8) {
            throw ParseError("非法的地址宽度 " + std::to_string(addr_size));
        }

        CuContext cu;
        cu.unit_base = unit_start;
        cu.addr_size = addr_size;
        cu.offset_size = offset_size;
        cu.str = str_;
        cu.line_str = line_str_;
        cu.str_offsets = str_offsets_;
        cu.addr = addr_;

        const std::unordered_map<std::uint64_t, Abbrev>& abbrevs =
            abbrev_table(abbrev_offset);

        // 第一遍：只扫 CU 自己的 DIE，拿到 DW_AT_str_offsets_base / DW_AT_addr_base。
        // 这两个基址是解析 DW_FORM_strx / DW_FORM_addrx 的前提，而它们在 CU DIE 里
        // 出现的顺序不固定，所以先不解析字符串、只取值，再从头正式解析。
        prescan_bases(r.pos(), cu, abbrevs);

        // 登记该单元：collect() 里解析 location 时需要 addr_size / .debug_addr 基址。
        const std::uint32_t cu_index = static_cast<std::uint32_t>(unit_contexts_.size());
        unit_contexts_.push_back(cu);

        // 第二遍：完整解析 DIE 树。
        Reader d(info_.data, info_.size, r.pos(), ".debug_info");
        std::uint32_t depth = 0;
        std::string cu_source = "globals";
        bool source_fixed = false;
        while (d.pos() < unit_end) {
            const std::size_t die_off = d.pos();
            const std::uint64_t code = d.uleb();
            if (code == 0) { // null entry：结束当前节点的子节点列表
                if (depth > 0) --depth;
                continue;
            }
            auto ab_it = abbrevs.find(code);
            if (ab_it == abbrevs.end()) {
                throw ParseError("找不到 abbrev 编号 " + std::to_string(code) +
                                 "（DIE " + hex(die_off) + "）");
            }
            const Abbrev& ab = ab_it->second;

            Die die;
            die.offset = die_off;
            die.depth = depth;
            die.tag = ab.tag;
            for (const AbbrevAttr& spec : ab.attrs) {
                FormValue v;
                if (spec.form == kFormImplicitConst) {
                    v.form = kFormImplicitConst;
                    v.u = static_cast<std::uint64_t>(spec.implicit_const);
                    v.s = spec.implicit_const;
                    v.is_signed = true;
                } else {
                    v = read_form(d, spec.form, cu);
                }
                apply_attr(die.attrs, spec.attr, v, cu);
            }

            if (!source_fixed && ab.tag == kTagCompileUnit && die.attrs.has_name) {
                const std::string normalized = normalize_source_path(die.attrs.name);
                cu_source = normalized.empty() ? "globals" : normalized;
                source_fixed = true;
            }
            die.source_idx = intern_source(cu_source);

            if (d.pos() > unit_end) {
                throw ParseError("DIE 越过单元结尾（DIE " + hex(die_off) + "）");
            }
            die_cu_.emplace(die.offset, cu_index);
            die_index_.emplace(die.offset, static_cast<std::uint32_t>(dies_.size()));
            dies_.push_back(std::move(die));

            if (ab.children) ++depth;
        }
    }

    void prescan_bases(std::size_t die_start, CuContext& cu,
                       const std::unordered_map<std::uint64_t, Abbrev>& abbrevs) {
        Reader r(info_.data, info_.size, die_start, ".debug_info");
        if (r.remaining() == 0) return;
        const std::uint64_t code = r.uleb();
        if (code == 0) return;
        auto it = abbrevs.find(code);
        if (it == abbrevs.end()) return;
        for (const AbbrevAttr& spec : it->second.attrs) {
            if (spec.form == kFormImplicitConst) {
                if (spec.attr == kAtStrOffsetsBase) {
                    cu.str_offsets_base = static_cast<std::uint64_t>(spec.implicit_const);
                } else if (spec.attr == kAtAddrBase) {
                    cu.addr_base = static_cast<std::uint64_t>(spec.implicit_const);
                }
                continue;
            }
            // resolve_strings = false：这一步只关心常量值，字符串索引不解析。
            const FormValue v = read_form(r, spec.form, cu, false);
            if (spec.attr == kAtStrOffsetsBase) {
                cu.str_offsets_base = v.u;
            } else if (spec.attr == kAtAddrBase) {
                cu.addr_base = v.u;
            }
        }
    }

    // ---- form 读取 --------------------------------------------------------
    std::uint64_t form_uint(Reader& r, std::uint64_t form, std::uint8_t offset_size,
                            std::uint8_t addr_size) {
        switch (form) {
        case kFormData1:
        case kFormRef1:
        case kFormStrx1:
        case kFormAddrx1:
            return r.u8();
        case kFormData2:
        case kFormRef2:
        case kFormStrx2:
        case kFormAddrx2:
            return r.u16();
        case kFormData4:
        case kFormRef4:
        case kFormStrx4:
        case kFormAddrx4:
            return r.u32();
        case kFormStrx3:
        case kFormAddrx3:
            return r.u24();
        case kFormData8:
        case kFormRef8:
        case kFormRefSig8:
            return r.u64();
        case kFormStrx:
        case kFormAddrx:
        case kFormUdata:
        case kFormRefUdata:
            return r.uleb();
        case kFormAddr:
            return read_address(r, addr_size);
        case kFormSecOffset:
            return (offset_size == 8) ? r.u64() : r.u32();
        default:
            throw ParseError("不支持的无符号 form: " + hex(form));
        }
    }

    std::string strx_at(const CuContext& cu, std::uint64_t index) {
        if (cu.str_offsets.data == nullptr) {
            throw ParseError("DW_FORM_strx 需要 .debug_str_offsets 段");
        }
        const std::uint64_t offset =
            cu.str_offsets_base + index * static_cast<std::uint64_t>(cu.offset_size);
        if (offset > cu.str_offsets.size ||
            cu.str_offsets.size - offset < cu.offset_size) {
            throw ParseError(".debug_str_offsets 索引越界: " + hex(index));
        }
        const std::uint64_t str_off =
            read_le(cu.str_offsets.data + offset, cu.offset_size);
        return string_at(cu.str, str_off, ".debug_str");
    }

    FormValue read_form(Reader& r, std::uint64_t form, const CuContext& cu,
                        bool resolve_strings = true) {
        FormValue v;
        // DW_FORM_indirect 可以先指向另一个 indirect，做有限次展开。
        for (int guard = 0; form == kFormIndirect; ++guard) {
            if (guard >= 8) throw ParseError("DW_FORM_indirect 嵌套过深");
            form = r.uleb();
        }
        v.form = form;

        switch (form) {
        case kFormAddr:
            v.u = read_address(r, cu.addr_size);
            break;
        case kFormBlock1: {
            const std::uint64_t n = r.u8();
            v.blob = r.cursor();
            v.blob_len = static_cast<std::size_t>(n);
            r.skip(n);
            break;
        }
        case kFormBlock2: {
            const std::uint64_t n = r.u16();
            v.blob = r.cursor();
            v.blob_len = static_cast<std::size_t>(n);
            r.skip(n);
            break;
        }
        case kFormBlock4: {
            const std::uint64_t n = r.u32();
            v.blob = r.cursor();
            v.blob_len = static_cast<std::size_t>(n);
            r.skip(n);
            break;
        }
        case kFormBlock: {
            const std::uint64_t n = r.uleb();
            v.blob = r.cursor();
            v.blob_len = static_cast<std::size_t>(n);
            r.skip(n);
            break;
        }
        case kFormExprloc: {
            const std::uint64_t n = r.uleb();
            v.blob = r.cursor();
            v.blob_len = static_cast<std::size_t>(n);
            r.skip(n);
            break;
        }
        case kFormData1:
        case kFormData2:
        case kFormData4:
        case kFormData8:
        case kFormFlag:
        case kFormRef1:
        case kFormRef2:
        case kFormRef4:
        case kFormRef8:
        case kFormRefUdata:
        case kFormSecOffset:
        case kFormStrx:
        case kFormStrx1:
        case kFormStrx2:
        case kFormStrx3:
        case kFormStrx4:
        case kFormAddrx:
        case kFormAddrx1:
        case kFormAddrx2:
        case kFormAddrx3:
        case kFormAddrx4:
            v.u = form_uint(r, form, cu.offset_size, cu.addr_size);
            break;
        case kFormSdata:
            v.s = r.sleb();
            v.is_signed = true;
            v.u = static_cast<std::uint64_t>(v.s);
            break;
        case kFormUdata:
            v.u = r.uleb();
            break;
        case kFormString:
            if (resolve_strings) {
                v.text = r.cstr();
                v.has_text = true;
            } else {
                r.cstr();
            }
            break;
        case kFormStrp: {
            const std::uint64_t off = (cu.offset_size == 8) ? r.u64() : r.u32();
            if (resolve_strings) {
                v.text = string_at(cu.str, off, ".debug_str");
                v.has_text = true;
            }
            break;
        }
        case kFormLineStrp: {
            const std::uint64_t off = (cu.offset_size == 8) ? r.u64() : r.u32();
            if (resolve_strings) {
                v.text = string_at(cu.line_str, off, ".debug_line_str");
                v.has_text = true;
            }
            break;
        }
        case kFormStrpSup:
        case kFormRefSup4:
        case kFormRefSup8: {
            // 补充调试信息（.dwo）里的引用，本模块不解析，只消费掉字节：
            // ref_sup4 固定 4 字节，ref_sup8 固定 8 字节，strp_sup 用 offset_size。
            unsigned n = 4;
            if (form == kFormRefSup8) {
                n = 8;
            } else if (form == kFormStrpSup) {
                n = (cu.offset_size == 8) ? 8 : 4;
            }
            r.skip(n);
            break;
        }
        case kFormRefAddr: {
            const std::uint64_t off = (cu.offset_size == 8) ? r.u64() : r.u32();
            v.u = off;
            break;
        }
        case kFormRefSig8:
            v.u = r.u64();
            break;
        case kFormFlagPresent:
            v.u = 1;
            break;
        case kFormData16:
            r.skip(16);
            break;
        case kFormImplicitConst:
            // 值在 abbrev 里，调用方负责填入；这里没有字节可读。
            v.u = 0;
            break;
        case kFormLoclistx:
        case kFormRnglistx:
            v.u = r.uleb();
            break;
        default:
            throw ParseError("不支持的 DW_FORM 0x" + hex(form) + "（偏移 " + hex(r.pos()) +
                             "）");
        }

        // strx / addrx 要把索引换算成真正的字符串 / 地址索引（地址在取 location 时用）。
        if (resolve_strings &&
            (form == kFormStrx || form == kFormStrx1 || form == kFormStrx2 ||
             form == kFormStrx3 || form == kFormStrx4)) {
            v.text = strx_at(cu, v.u);
            v.has_text = true;
        }
        return v;
    }

    void apply_attr(AttrData& a, std::uint64_t attr, const FormValue& v,
                    const CuContext& cu) {
        switch (attr) {
        case kAtName:
            if (v.has_text) {
                a.name = v.text;
                a.has_name = true;
            }
            break;
        case kAtType:
            if (is_ref_form(v.form)) {
                a.type_off = ref_to_offset(v, cu);
                a.has_type = true;
            }
            break;
        case kAtSpecification:
            if (is_ref_form(v.form)) {
                a.spec_off = ref_to_offset(v, cu);
                a.has_spec = true;
            }
            break;
        case kAtDeclaration:
            a.declaration = (v.form == kFormFlagPresent) || (v.u != 0);
            break;
        case kAtLocation:
            a.has_location = true;
            a.location = v.blob;
            a.location_len = v.blob_len;
            break;
        case kAtDataMemberLocation:
            if (v.blob != nullptr) {
                std::int64_t offset = 0;
                if (eval_member_offset(v.blob, v.blob_len, cu.addr_size, offset)) {
                    a.member_offset = offset;
                    a.has_member_offset = true;
                }
            } else {
                a.member_offset = v.is_signed ? v.s : static_cast<std::int64_t>(v.u);
                a.has_member_offset = true;
            }
            break;
        case kAtByteSize:
            a.byte_size = static_cast<std::uint32_t>(v.u);
            a.has_byte_size = true;
            break;
        case kAtEncoding:
            a.encoding = v.is_signed ? v.s : static_cast<std::int64_t>(v.u);
            a.has_encoding = true;
            break;
        case kAtStrOffsetsBase:
            a.str_offsets_base = v.u;
            a.has_str_offsets_base = true;
            break;
        case kAtAddrBase:
            a.addr_base = v.u;
            a.has_addr_base = true;
            break;
        default:
            break;
        }
    }

    // ---- 类型解析 ---------------------------------------------------------
    const TypeInfo& unknown_type() {
        static const TypeInfo kUnknown;
        return kUnknown;
    }

    std::uint32_t intern_source(const std::string& source) {
        auto it = source_ids_.find(source);
        if (it != source_ids_.end()) return it->second;
        const std::uint32_t id = static_cast<std::uint32_t>(sources_.size());
        sources_.push_back(source);
        source_ids_.emplace(source, id);
        return id;
    }

    const TypeInfo& resolve_type(std::uint64_t offset, int depth) {
        auto cached = type_cache_.find(offset);
        if (cached != type_cache_.end()) return cached->second;
        if (depth > kMaxTypeDepth) return unknown_type();
        auto die_it = die_index_.find(offset);
        if (die_it == die_index_.end()) return unknown_type();
        // 防御恶意/损坏 ELF 造成的类型环。
        if (!resolving_.insert(offset).second) return unknown_type();

        TypeInfo info = compute_type(dies_[die_it->second], depth);
        resolving_.erase(offset);
        return type_cache_.emplace(offset, std::move(info)).first->second;
    }

    TypeInfo compute_type(const Die& d, int depth) {
        TypeInfo info;
        switch (d.tag) {
        case kTagTypedef:
        case kTagConstType:
        case kTagVolatileType:
            // typedef / const / volatile 直接穿透（Python 的 resolve_type 同样处理）。
            if (d.attrs.has_type) return resolve_type(d.attrs.type_off, depth + 1);
            break;
        case kTagStructureType:
        case kTagClassType:
            info.kind = TypeKind::Struct;
            info.size = d.attrs.has_byte_size ? d.attrs.byte_size : 0;
            info.members = build_members(d);
            return info;
        case kTagArrayType:
            // 数组不展开也不输出，size 只用于判断（不是 1/2/4 也就直接跳过）。
            info.kind = TypeKind::Array;
            info.size = d.attrs.has_byte_size ? d.attrs.byte_size : 0;
            return info;
        case kTagPointerType:
            // Python 里指针的 size 固定写死 4。
            info.kind = TypeKind::Pointer;
            info.size = 4;
            return info;
        case kTagBaseType:
            info.size = d.attrs.has_byte_size ? d.attrs.byte_size : 0;
            // DW_ATE_float == 4；编码缺失时退化为按名字 "float" 判断。
            if ((d.attrs.has_encoding && d.attrs.encoding == 4) ||
                (d.attrs.has_name && d.attrs.name == "float")) {
                info.kind = TypeKind::Float;
            } else if (d.attrs.has_encoding && d.attrs.encoding == 7) {
                info.kind = TypeKind::Uint;
            } else {
                info.kind = TypeKind::Int;
            }
            return info;
        case kTagEnumerationType:
            info.kind = TypeKind::Int;
            info.size = d.attrs.has_byte_size ? d.attrs.byte_size : 4; // 默认 4
            return info;
        default:
            break;
        }
        if (d.attrs.has_type) return resolve_type(d.attrs.type_off, depth + 1);
        return info; // unknown, size 0
    }

    // 取直接子节点里的 DW_TAG_member（对应 Python 的 build_member_tree）。
    std::vector<MemberInfo> build_members(const Die& parent) {
        std::vector<MemberInfo> members;
        auto it = die_index_.find(parent.offset);
        if (it == die_index_.end()) return members;
        const std::uint32_t child_depth = parent.depth + 1;
        for (std::size_t i = static_cast<std::size_t>(it->second) + 1; i < dies_.size();
             ++i) {
            const Die& d = dies_[i];
            if (d.depth < child_depth) break; // 离开父节点的子树
            if (d.depth > child_depth) continue;
            if (d.tag != kTagMember) continue;
            if (!d.attrs.has_name || d.attrs.name.empty()) continue;
            if (!d.attrs.has_member_offset) continue;
            if (!d.attrs.has_type) continue;
            MemberInfo m;
            m.name = d.attrs.name;
            m.offset = d.attrs.member_offset;
            m.type_off = d.attrs.type_off;
            members.push_back(std::move(m));
        }
        return members;
    }

    // ---- 变量收集与展开 ---------------------------------------------------
    std::vector<DwarfVar> collect() {
        // 1) 按 Python 的逻辑分出声明（declaration）与定义（带 location）。
        struct Decl {
            std::string name;
            std::uint64_t type_off = 0;
        };
        std::unordered_map<std::uint64_t, Decl> decls;
        std::vector<const Die*> defs;
        for (const Die& d : dies_) {
            if (d.tag != kTagVariable) continue;
            const bool has_name = d.attrs.has_name && !d.attrs.name.empty();
            if (d.attrs.declaration) {
                if (has_name && d.attrs.has_type) {
                    decls.emplace(d.offset, Decl{d.attrs.name, d.attrs.type_off});
                }
                continue;
            }
            if (d.attrs.has_location) defs.push_back(&d);
        }

        // 2) 逐个定义展开成可绘制标量。
        std::vector<Row> rows;
        std::unordered_set<std::string> seen; // key = path + '\0' + address
        for (const Die* d : defs) {
            std::string name = d->attrs.has_name ? d->attrs.name : std::string();
            std::uint64_t type_off = d->attrs.type_off;
            bool has_type = d->attrs.has_type;
            if (d->attrs.has_spec) {
                auto spec = decls.find(d->attrs.spec_off);
                if (spec != decls.end()) {
                    if (name.empty()) name = spec->second.name;
                    if (!has_type) {
                        type_off = spec->second.type_off;
                        has_type = true;
                    }
                }
            }
            if (name.empty() || !has_type) continue;

            std::uint32_t address = 0;
            if (!parse_location_address(d->attrs.location, d->attrs.location_len, cu_of(d),
                                        address)) {
                continue;
            }
            if (!in_ram_window(address)) continue;

            expand_plottable(name, address, type_off, 0, d->source_idx, rows, seen);
        }

        std::stable_sort(rows.begin(), rows.end(), [](const Row& a, const Row& b) {
            if (a.key_source != b.key_source) return a.key_source < b.key_source;
            return a.key_name < b.key_name;
        });

        std::vector<DwarfVar> out;
        out.reserve(rows.size());
        for (const Row& r : rows) {
            DwarfVar var;
            var.name = r.name;
            var.address = r.address;
            var.size = r.size;
            var.kind = r.kind;
            var.source = r.source;
            out.push_back(std::move(var));
        }
        return out;
    }

    // 每个单元解析时把 CuContext 记下来，供 collect() 里解析 location 使用。
    const CuContext& cu_of(const Die* die) const {
        auto it = die_cu_.find(die->offset);
        if (it != die_cu_.end()) return unit_contexts_[it->second];
        static const CuContext kEmpty;
        return kEmpty;
    }

    void expand_plottable(const std::string& path, std::uint32_t base_addr,
                          std::uint64_t type_off, int depth, std::uint32_t source_idx,
                          std::vector<Row>& rows, std::unordered_set<std::string>& seen) {
        if (depth > kMaxStructDepth) return;

        const TypeInfo& ti = resolve_type(type_off, 0);
        if (ti.kind == TypeKind::Struct) {
            for (const MemberInfo& m : ti.members) {
                const std::string child =
                    path.empty() ? m.name : path + "." + m.name;
                const std::int64_t addr =
                    static_cast<std::int64_t>(base_addr) + m.offset;
                if (addr < 0 || addr > 0xffffffffll) continue;
                expand_plottable(child, static_cast<std::uint32_t>(addr), m.type_off,
                                 depth + 1, source_idx, rows, seen);
            }
            return;
        }
        if (ti.kind == TypeKind::Array || ti.kind == TypeKind::Pointer) return;

        if (ti.size != 1 && ti.size != 2 && ti.size != 4) return;
        const std::uint32_t size = ti.size;

        // 与 Python 的 expand_plottable 末尾 + kind_to_tsv 保持一致：
        // 类型解析不出 kind 时，4 字节当 float，其余当 int；
        // float 只有 size==4 才输出 'f'，否则按 int 输出。
        TypeKind kind = ti.kind;
        if (kind != TypeKind::Float && kind != TypeKind::Int && kind != TypeKind::Uint) {
            kind = (size == 4) ? TypeKind::Float : TypeKind::Int;
        }
        char kind_char = 'i';
        if (kind == TypeKind::Float && size == 4) {
            kind_char = 'f';
        } else if (kind == TypeKind::Uint) {
            kind_char = 'u';
        }

        // 去重键是 (name, address)，与 Python 的 seen 集合一致。
        std::string key = path;
        key.push_back('\0');
        key.append(std::to_string(base_addr));
        if (!seen.insert(std::move(key)).second) return;

        Row row;
        row.name = path;
        row.address = base_addr;
        row.size = size;
        row.kind = kind_char;
        row.source = sources_[source_idx];
        row.key_source = ascii_lower(row.source);
        row.key_name = ascii_lower(row.name);
        rows.push_back(std::move(row));
    }

    const ElfImage& elf_;
    SectionView info_;
    SectionView abbrev_;
    SectionView str_;
    SectionView line_str_;
    SectionView str_offsets_;
    SectionView addr_;

    std::vector<Die> dies_;
    std::unordered_map<std::uint64_t, std::uint32_t> die_index_;
    std::vector<std::string> sources_;
    std::unordered_map<std::string, std::uint32_t> source_ids_;

    std::unordered_map<std::uint64_t, std::unordered_map<std::uint64_t, Abbrev>>
        abbrev_cache_;

    std::unordered_map<std::uint64_t, TypeInfo> type_cache_;
    std::unordered_set<std::uint64_t> resolving_;

    std::vector<CuContext> unit_contexts_;
    std::unordered_map<std::uint64_t, std::uint32_t> die_cu_;
};

// ---------------------------------------------------------------------------
// 文件读取
// ---------------------------------------------------------------------------
bool read_whole_file(const std::filesystem::path& path, std::vector<std::uint8_t>& out,
                     std::string& err) {
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    if (!in) {
        err = "无法打开 ELF 文件: " + path.string();
        return false;
    }
    const std::streamoff size = in.tellg();
    if (size <= 0) {
        err = "ELF 文件为空: " + path.string();
        return false;
    }
    // GUI 可能被用户随便指一个大文件，先挡掉明显不合理的。
    constexpr std::uint64_t kMaxBytes = 512ull * 1024ull * 1024ull;
    if (static_cast<std::uint64_t>(size) > kMaxBytes) {
        err = "ELF 文件过大（超过 512MB）: " + path.string();
        return false;
    }
    out.resize(static_cast<std::size_t>(size));
    in.seekg(0, std::ios::beg);
    in.read(reinterpret_cast<char*>(out.data()), static_cast<std::streamsize>(size));
    if (!in) {
        err = "读取 ELF 文件失败: " + path.string();
        return false;
    }
    return true;
}

}  // namespace

bool load_dwarf_variables(const std::filesystem::path& elf,
                          std::vector<DwarfVar>& out, std::string& err) {
    out.clear();
    err.clear();
    try {
        std::error_code ec;
        if (!std::filesystem::is_regular_file(elf, ec) || ec) {
            err = "ELF 文件不存在或不可读: " + elf.string();
            return false;
        }

        std::vector<std::uint8_t> bytes;
        if (!read_whole_file(elf, bytes, err)) return false;

        ElfImage image(std::move(bytes));
        DwarfParser parser(image);
        std::vector<DwarfVar> vars = parser.run();
        out = std::move(vars);
        return true;
    } catch (const std::exception& e) {
        err = e.what();
        out.clear();
        return false;
    } catch (...) {
        err = "解析 DWARF 时发生未知错误";
        out.clear();
        return false;
    }
}

}  // namespace md
