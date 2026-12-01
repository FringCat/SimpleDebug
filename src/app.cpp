#include "app.hpp"

#include <GLFW/glfw3.h>
#include <implot.h>

#include <imgui.h>
#include <imgui_internal.h>
#include <imgui_impl_glfw.h>
#include <imgui_impl_opengl3.h>

#include <algorithm>
#include <atomic>
#include <map>
#include <unordered_set>
#include <cmath>
#include <chrono>
#include <filesystem>
#include <mutex>
#include <sstream>
#include <thread>

#include "elf_scope.hpp"
#include "file_dialog.hpp"
#include "flash_runner.hpp"
#include "flash_script.hpp"
#include "hss_sampler.hpp"
#include "i18n.hpp"
#include "jlink_devices.hpp"
#include "jlink_drv.hpp"
#include "platform.hpp"
#include "project.hpp"
#include "scope_ring.hpp"

#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <functional>
#include <iomanip>

namespace md {

namespace {
// --root 指定的仓库根目录；空表示自动推断。
std::filesystem::path g_root_hint;

// 判断一个目录像不像源码仓库（有脚本 / 构建产物 / CMake 工程）。
bool looks_like_repo(const std::filesystem::path& p) {
  std::error_code ec;
  return std::filesystem::exists(p / "scripts" / "elf_vars.py", ec) ||
         std::filesystem::exists(p / "debug" / "flash.jlink", ec) ||
         std::filesystem::exists(p / "third_party" / "imgui" / "imgui.cpp", ec);
}

std::filesystem::path repo_root() {
  if (!g_root_hint.empty()) {
    return g_root_hint;
  }
  std::error_code ec;
  const std::filesystem::path cwd = std::filesystem::current_path(ec);
  if (!ec) {
    if (looks_like_repo(cwd)) return cwd;
    if (looks_like_repo(cwd.parent_path())) return cwd.parent_path();
  }
  // 从安装位置（例如 build/bin）逐级向上找，避免"靠启动目录猜"。
  std::filesystem::path dir = program_dir();
  for (int i = 0; i < 5 && !dir.empty(); ++i) {
    if (looks_like_repo(dir)) return dir;
    const std::filesystem::path parent = dir.parent_path();
    if (parent.empty() || parent == dir) break;
    dir = parent;
  }
  return ec ? std::filesystem::path() : cwd;
}

constexpr float kScopeFollowXSpanDefault = 1000.0f;
constexpr float kScopeFollowXSpanMin = 20.0f;
constexpr float kScopeAxisWheelZoom = 0.06f;

float scope_axis_wheel_zoom(float wheel) {
  return std::exp(-wheel * kScopeAxisWheelZoom);
}

// 2K / 125%–150% DPI 时不按满倍率放大，避免控件过大
float layout_scale(float monitor_scale) {
  if (monitor_scale <= 1.01f) {
    return 1.0f;
  }
  return 1.0f + (monitor_scale - 1.0f) * 0.4f;
}

ImVec2 text_button_size(const char* label, float min_width = 0.0f) {
  const ImGuiStyle& style = ImGui::GetStyle();
  const ImVec2 text = ImGui::CalcTextSize(label);
  float w = text.x + style.FramePadding.x * 2.0f + 6.0f;
  if (min_width > 0.0f && w < min_width) {
    w = min_width;
  }
  return ImVec2(w, ImGui::GetFrameHeight());
}

/** 标签与输入框分两行，占满当前面板宽度，避免窄窗口下 ImGui 内置分列重叠。 */
void labeled_input_text(const char* label, const char* id, char* buf,
                        std::size_t buf_size) {
  ImGui::TextUnformatted(label);
  ImGui::SetNextItemWidth(-1.0f);
  ImGui::InputText(id, buf, buf_size);
}

// step / fast_step 必须显式给：ImGui::InputInt 默认 step = 1，速度 4000kHz 想改到
// 8000 就得点 4000 次（旧版就是这个坑）。
void labeled_input_int(const char* label, const char* id, int* value, int step = 100,
                       int fast_step = 1000, const char* hint = nullptr) {
  ImGui::TextUnformatted(label);
  ImGui::SetNextItemWidth(-1.0f);
  ImGui::PushID(id);
  ImGui::InputInt("##v", value, step, fast_step);
  if (hint != nullptr && ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip)) {
    ImGui::SetTooltip("%s", hint);
  }
  ImGui::PopID();
}

void labeled_path_with_browse(
    const char* label, const char* input_id, char* buf, std::size_t buf_size,
    const char* browse_label, const std::filesystem::path& repo_root,
    const std::function<FilePickResult(std::filesystem::path&, std::string&)>& picker,
    const std::function<void(const std::string&)>& on_fail) {
  const char* id_suffix = input_id;
  if (id_suffix[0] == '#' && id_suffix[1] == '#') {
    id_suffix += 2;
  }
  ImGui::PushID(id_suffix);
  ImGui::TextUnformatted(label);
  const float gap = ImGui::GetStyle().ItemSpacing.x;
  const float row_w = ImGui::GetContentRegionAvail().x;
  const ImVec2 btn_sz = text_button_size(browse_label, 48.0f);
  const float btn_h = ImGui::GetFrameHeight();

  const ImGuiInputTextFlags ro = ImGuiInputTextFlags_ReadOnly;
  if (row_w < btn_sz.x + gap + 48.0f) {
    ImGui::SetNextItemWidth(-1.0f);
    ImGui::InputText("##path", buf, buf_size, ro);
    if (ImGui::Button(browse_label, ImVec2(-1.0f, btn_h))) {
      std::filesystem::path picked;
      std::string err;
      const FilePickResult r = picker(picked, err);
      if (r == FilePickResult::Selected) {
        const std::string rel = path_for_project(picked, repo_root);
        snprintf(buf, buf_size, "%s", rel.c_str());
      } else if (r == FilePickResult::Failed && on_fail) {
        on_fail(err);
      }
    }
    ImGui::PopID();
    return;
  }
  ImGui::SetNextItemWidth(row_w - btn_sz.x - gap);
  ImGui::InputText("##path", buf, buf_size, ro);
  ImGui::SameLine(0.0f, gap);
  if (ImGui::Button(browse_label, btn_sz)) {
    std::filesystem::path picked;
    std::string err;
    const FilePickResult r = picker(picked, err);
    if (r == FilePickResult::Selected) {
      const std::string rel = path_for_project(picked, repo_root);
      snprintf(buf, buf_size, "%s", rel.c_str());
    } else if (r == FilePickResult::Failed && on_fail) {
      on_fail(err);
    }
  }
  ImGui::PopID();
}

void draw_checkbox_row_3(const char* l0, bool* v0, const char* l1, bool* v1,
                         const char* l2, bool* v2, float panel_w) {
  const float gap = ImGui::GetStyle().ItemSpacing.x;
  const float box = ImGui::GetFrameHeight();
  const float w0 = ImGui::CalcTextSize(l0).x + box;
  const float w1 = ImGui::CalcTextSize(l1).x + box;
  const float w2 = ImGui::CalcTextSize(l2).x + box;
  if (panel_w >= w0 + w1 + w2 + gap * 2.0f) {
    ImGui::Checkbox(l0, v0);
    ImGui::SameLine(0.0f, gap);
    ImGui::Checkbox(l1, v1);
    ImGui::SameLine(0.0f, gap);
    ImGui::Checkbox(l2, v2);
    return;
  }
  ImGui::Checkbox(l0, v0);
  ImGui::Checkbox(l1, v1);
  ImGui::Checkbox(l2, v2);
}

void draw_input_with_button(const char* input_id, char* input_buf,
                            std::size_t input_cap, const char* button_label,
                            const char* button_id,
                            const std::function<void()>& on_button,
                            const char* hint = nullptr) {
  const float gap = ImGui::GetStyle().ItemSpacing.x;
  const float row_w = ImGui::GetContentRegionAvail().x;
  const ImVec2 btn_sz = text_button_size(button_label, 52.0f);
  const float btn_h = ImGui::GetFrameHeight();
  const char* placeholder = hint != nullptr ? hint : "";

  if (row_w < btn_sz.x + gap + 80.0f) {
    ImGui::SetNextItemWidth(-1.0f);
    ImGui::InputTextWithHint(input_id, placeholder, input_buf, input_cap);
    if (ImGui::Button(button_label, ImVec2(-1.0f, btn_h))) {
      on_button();
    }
    return;
  }
  ImGui::SetNextItemWidth(row_w - btn_sz.x - gap);
  ImGui::InputTextWithHint(input_id, placeholder, input_buf, input_cap);
  ImGui::SameLine(0.0f, gap);
  ImGui::PushID(button_id);
  if (ImGui::Button(button_label, btn_sz)) {
    on_button();
  }
  ImGui::PopID();
}

// 字体 token：正文 15、标题 18、等宽 14.25、辅助 13（提示/空状态/表头）。
// 只在这里定义尺寸与加载，界面代码里一律 PushFont(g_font_xxx)，不写字号。
ImFont* g_font_title = nullptr;
ImFont* g_font_mono = nullptr;
ImFont* g_font_small = nullptr;

// ImGui 默认字体无 CJK。glyph_ranges 须指向静态/持久内存（图集在 Init 时才 Build）。
void load_ui_fonts(float ui_scale) {
  ImGuiIO& io = ImGui::GetIO();
  const float font_size = 15.0f * ui_scale;
  const ImWchar* ranges = io.Fonts->GetGlyphRangesChineseSimplifiedCommon();
  static const ImWchar kBrowseGlyphs[] = {0x6D4F, 0x89C8, 0};  // 浏览

  struct FontCand {
    const char* path;
    int font_no;  // TTC 里的 face 索引（NotoSansCJK: 2 = SC）
  };
  static const FontCand kFonts[] = {
#if defined(_WIN32)
      // 字体路径写死会踩坑：不同 Windows 版本装的 CJK 字体不一样，这里按常见程度排序。
      {"C:\\Windows\\Fonts\\msyh.ttc", 0},    // 微软雅黑（Win7+）
      {"C:\\Windows\\Fonts\\msyh.ttf", 0},    // 老版雅黑
      {"C:\\Windows\\Fonts\\Deng.ttf", 0},    // 等线（Win10+）
      {"C:\\Windows\\Fonts\\simhei.ttf", 0},  // 黑体
      {"C:\\Windows\\Fonts\\simsun.ttc", 0},  // 宋体
#elif defined(__APPLE__)
      {"/System/Library/Fonts/PingFang.ttc", 0},
      {"/System/Library/Fonts/STHeiti Light.ttc", 0},
      {"/Library/Fonts/Arial Unicode.ttf", 0},
#else
      {"/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc", 2},
      {"/usr/share/fonts/truetype/noto/NotoSansCJK-Regular.ttc", 2},
      {"/usr/share/fonts/noto-cjk/NotoSansCJK-Regular.ttc", 2},
      {"/usr/share/fonts/truetype/droid/DroidSansFallbackFull.ttf", 0},
      {"/usr/share/fonts/truetype/wqy/wqy-microhei.ttc", 0},
      {"/usr/share/fonts/truetype/arphic/uming.ttc", 0},
#endif
  };

  // 等宽字体：日志和 RTT 文本要用，只带 ASCII 就够（省图集，加载也快）。
  static const ImWchar kAsciiGlyphs[] = {0x20, 0x7E, 0};
  static const FontCand kMonoFonts[] = {
#if defined(_WIN32)
      {"C:\\Windows\\Fonts\\consola.ttf", 0},
      {"C:\\Windows\\Fonts\\cour.ttf", 0},
#elif defined(__APPLE__)
      {"/System/Library/Fonts/Menlo.ttc", 0},
#else
      {"/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf", 0},
      {"/usr/share/fonts/truetype/liberation/LiberationMono-Regular.ttf", 0},
#endif
  };

  io.Fonts->Clear();
  io.Fonts->TexDesiredWidth = 8192;
  g_font_title = nullptr;
  g_font_mono = nullptr;
  g_font_small = nullptr;

  for (const FontCand& cand : kFonts) {
    if (!std::filesystem::exists(cand.path)) {
      continue;
    }
    ImFontConfig cfg{};
    cfg.OversampleH = 2;
    cfg.OversampleV = 2;
    cfg.PixelSnapH = true;
    cfg.FontNo = cand.font_no;
    ImFont* font = io.Fonts->AddFontFromFileTTF(cand.path, font_size, &cfg, ranges);
    if (font == nullptr) {
      continue;
    }
    ImFontConfig merge{};
    merge.MergeMode = true;
    merge.FontNo = cand.font_no;
    io.Fonts->AddFontFromFileTTF(cand.path, font_size, &merge, kBrowseGlyphs);
    io.FontDefault = font;

    // 标题字体：同一字族，大一号，用于面板标题和数值。
    ImFontConfig title_cfg{};
    title_cfg.OversampleH = 2;
    title_cfg.OversampleV = 2;
    title_cfg.PixelSnapH = true;
    title_cfg.FontNo = cand.font_no;
    g_font_title = io.Fonts->AddFontFromFileTTF(cand.path, font_size * 1.2f, &title_cfg, ranges);

    // 辅助字号：提示文字、空状态、表头、单位。比正文小一级但仍是 13px 左右，
    // 低于 12 在这个 DPI 上就开始糊了。
    ImFontConfig small_cfg{};
    small_cfg.OversampleH = 2;
    small_cfg.OversampleV = 2;
    small_cfg.PixelSnapH = true;
    small_cfg.FontNo = cand.font_no;
    g_font_small = io.Fonts->AddFontFromFileTTF(cand.path, font_size * 0.86f, &small_cfg, ranges);

    // 等宽字体除了 ASCII 还要带中文：日志里既有 JLinkExe 的英文输出，
    // 也有我们自己写的中文提示。Consolas/Courier 里没有汉字，单给范围没用，
    // 必须把界面字体以 MergeMode 合并进来当 CJK 回退。
    static ImVector<ImWchar> mono_ranges;
    const ImWchar* cjk = io.Fonts->GetGlyphRangesChineseSimplifiedCommon();
    for (const FontCand& mono : kMonoFonts) {
      if (!std::filesystem::exists(mono.path)) {
        continue;
      }
      ImFontConfig mono_cfg{};
      mono_cfg.OversampleH = 1;
      mono_cfg.OversampleV = 1;
      mono_cfg.PixelSnapH = true;
      mono_cfg.FontNo = mono.font_no;
      g_font_mono = io.Fonts->AddFontFromFileTTF(mono.path, font_size * 0.95f, &mono_cfg,
                                                 cjk);
      if (g_font_mono == nullptr) {
        continue;
      }
      // 同一个字号下把中文字形合并进等宽字体。
      ImFontConfig merge_cfg{};
      merge_cfg.MergeMode = true;
      merge_cfg.OversampleH = 1;
      merge_cfg.OversampleV = 1;
      merge_cfg.PixelSnapH = true;
      merge_cfg.FontNo = cand.font_no;
      io.Fonts->AddFontFromFileTTF(cand.path, font_size * 0.95f, &merge_cfg, cjk);
      break;
    }
    return;
  }
  io.Fonts->AddFontDefault();
}

float window_content_scale(GLFWwindow* window) {
  float sx = 1.0f;
  float sy = 1.0f;
  if (window != nullptr) {
    glfwGetWindowContentScale(window, &sx, &sy);
  } else if (GLFWmonitor* mon = glfwGetPrimaryMonitor()) {
    glfwGetMonitorContentScale(mon, &sx, &sy);
  }
  return layout_scale(std::max(sx, sy));
}

void glfw_content_scale_callback(GLFWwindow* window, float xscale, float yscale) {
  auto* app = static_cast<App*>(glfwGetWindowUserPointer(window));
  if (app != nullptr) {
    app->apply_ui_scale(layout_scale(std::max(xscale, yscale)));
  }
}
}  // namespace

class App::Impl {
public:
  std::filesystem::path root = repo_root();
  Project proj;
  std::filesystem::path project_path;
  std::filesystem::path generated_script = config_dir(root) / ".generated_flash.jlink";

  JLinkDrv jlink;
  ScopeRing ring;
  HssReader hss{jlink, ring};
  std::vector<ScopeChannelDef> scope_channels;
  std::vector<ElfScopeSymbol> scope_symbols;
  bool scope_var_tree_dirty = true;
  FlashRunner flash;
  JLinkDeviceDatabase devices;

  std::mutex rtt_mu;
  std::string rtt_accum;  // 兼容旧路径（未分通道时）
  // 按通道缓存：monitor 线程写、UI 线程取，统一由 rtt_mu 保护。
  std::array<std::string, 8> rtt_accum_ch;
  // 当前要读哪几个通道（位掩码，bit i = 通道 i）。UI 改它，monitor 线程读它。
  std::atomic<int> rtt_chan_mask{1};

  std::thread monitor_thread;
  std::atomic<bool> monitor_stop{false};

  // ---- 后台任务（连接 / 器件导入）----
  std::thread worker_thread;
  std::atomic<bool> worker_running{false};
  std::atomic<int> worker_code{0};  // 0 = 还没结果, 1 = 成功, 2 = 失败
  std::mutex worker_mu;
  std::string worker_kind;
  std::string worker_msg;
  // 超时/放弃：J-Link 被别的程序占着时 JLINKARM_Open/Connect 会一直阻塞
  // （SEGGER 还会弹它自己的探针选择框），没有超时的话界面就永远停在"连接中…"。
  std::atomic<unsigned long long> worker_gen{0};
  std::chrono::steady_clock::time_point worker_deadline{};
  int worker_timeout_ms = 8000;

  bool worker_busy() const { return worker_running.load(); }

  std::string worker_message() {
    std::lock_guard<std::mutex> lock(worker_mu);
    return worker_msg;
  }

  void start_worker(const std::string& kind, std::function<bool(std::string&)> fn,
                    int timeout_ms = 8000) {
    if (worker_running.load()) {
      return;
    }
    // 上一轮如果已经超时被放弃，线程可能还卡在 JLINKARM_* 里：不能再 join，
    // 直接把它丢给系统（进程退出时自然回收）。
    if (worker_thread.joinable()) {
      worker_thread.join();
    }
    worker_kind = kind;
    {
      std::lock_guard<std::mutex> lock(worker_mu);
      worker_msg.clear();
    }
    worker_code.store(0);
    worker_running.store(true);
    worker_timeout_ms = timeout_ms;
    worker_deadline = std::chrono::steady_clock::now() +
                      std::chrono::milliseconds(timeout_ms);
    const unsigned long long my_gen = worker_gen.fetch_add(1) + 1;
    worker_thread = std::thread([this, fn, my_gen]() {
      std::string msg;
      bool ok = false;
      try {
        ok = fn(msg);
      } catch (const std::exception& e) {
        msg = e.what();
        ok = false;
      } catch (...) {
        msg = "未知错误";
        ok = false;
      }
      // 被放弃的旧任务：结果直接丢掉，别去动新一轮的状态。
      if (worker_gen.load() != my_gen) {
        return;
      }
      {
        std::lock_guard<std::mutex> lock(worker_mu);
        worker_msg = msg;
      }
      worker_code.store(ok ? 1 : 2);
      worker_running.store(false);
    });
  }

  // 超时检查：返回 true 表示刚刚判超时（界面要给出提示并解锁）。
  bool check_worker_timeout() {
    if (!worker_running.load()) {
      return false;
    }
    if (std::chrono::steady_clock::now() < worker_deadline) {
      return false;
    }
    worker_gen.fetch_add(1);  // 让卡住的旧线程回来时被当成过期结果
    worker_running.store(false);
    worker_code.store(0);
    worker_kind.clear();
    // 卡住的线程不能再 join（会一起卡死），只能 detach。
    if (worker_thread.joinable()) {
      worker_thread.detach();
    }
    return true;
  }

  // 取走已完成任务的结果；没有结果时返回 false。
  bool take_worker_result(std::string& kind, bool& ok, std::string& msg) {
    if (worker_running.load() || worker_code.load() == 0) {
      return false;
    }
    kind = worker_kind;
    ok = worker_code.load() == 1;
    msg = worker_message();
    if (worker_thread.joinable()) {
      worker_thread.join();
    }
    worker_kind.clear();
    worker_code.store(0);
    return true;
  }

  void wait_worker() {
    // 最多等 2 秒：卡在驱动里的线程等不回来，进程退出时由系统回收。
    const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (worker_running.load() && std::chrono::steady_clock::now() < limit) {
      std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    if (worker_thread.joinable()) {
      if (worker_running.load()) {
        worker_thread.detach();
      } else {
        worker_thread.join();
      }
    }
    worker_running.store(false);
    worker_code.store(0);
    worker_kind.clear();
  }

  std::filesystem::path elf_path() const {
    return proj.elf.is_absolute() ? proj.elf : root / proj.elf;
  }

  void monitor_loop() {
    {
      std::string err;
      jlink.ensure_running(err);
    }
    char buf[512];
    using clock = std::chrono::steady_clock;
    auto last_rtt = clock::now();
    // ReadMem 高频会 halt CPU，干扰 FOC 中断更新变量；降低频率并用 ReadMemHW
    const auto period = std::chrono::microseconds(1000);
    while (!monitor_stop.load()) {
      const auto t0 = clock::now();
      hss.poll();
      // 按启用位掩码逐通道读（bit i = 通道 i），按通道分别缓存，
      // UI 侧再决定是混合显示（带 [chN] 前缀）还是只看某一个。
      //
      // 但 RTT 不能跟采样抢同一个 2ms 节拍：一个通道一次要 3~4 次 J-Link
      // 事务（读 WrOff/RdOff、两次缓冲搬运、回写 RdOff），3 个通道就能把
      // 一轮循环拖到 10ms 以上，采样间隔抖成锯齿 —— 波形"变形"就是这么来的。
      // 文本人眼看不过来，20ms 刷一次足够，中间把带宽让给 HSS 采样。
      // 用时间节流而不是"每 N 拍"：通道一多，一轮采样就可能超过 2ms，
      // 按拍计数会让 RTT 刷新率跟着掉（表现就是波形越多、RTT 越卡）。
      const auto now_rtt = clock::now();
      int mask = 0;
      if (now_rtt - last_rtt >= std::chrono::milliseconds(20)) {
        mask = rtt_chan_mask.load(std::memory_order_relaxed);
        last_rtt = now_rtt;
      }
      if (mask != 0) {
        std::lock_guard<std::mutex> lock(rtt_mu);
        for (int ch = 0; ch < 8; ++ch) {
          if ((mask & (1 << ch)) == 0) continue;
          const int n = jlink.rtt_read(static_cast<std::uint32_t>(ch), buf,
                                       static_cast<int>(sizeof(buf) - 1));
          if (n > 0) {
            rtt_accum_ch[static_cast<std::size_t>(ch)].append(buf, buf + n);
          }
        }
      }
      const auto elapsed = clock::now() - t0;
      if (elapsed < period) {
        std::this_thread::sleep_for(period - elapsed);
      }
    }
  }

  void stop_monitor() {
    monitor_stop = true;
    if (monitor_thread.joinable()) {
      monitor_thread.join();
    }
  }
};

namespace {

// ImGui 的 StyleColors*/apply_common_style_metrics 只覆盖一部分字段，
// 反复 ScaleAllSizes 会让 IndentSpacing / CellPadding 之类的字段越乘越大。
// 这里保存一份"未缩放"的基准样式，每次重建样式前先复原。
ImGuiStyle g_base_style;
bool g_base_style_ready = false;

// ---- 设计令牌 -------------------------------------------------------------
// 深色为主色调：低饱和蓝灰底 + 一个亮蓝强调色。所有面板只允许用这里的颜色，
// 避免各处 ImVec4 手写导致"偏蓝的蓝、偏紫的蓝"混在一起。
struct Palette {
  ImVec4 bg;          // 窗口底色
  ImVec4 surface;     // 面板/卡片
  ImVec4 raised;      // 输入框、按钮
  ImVec4 raised_hover;
  ImVec4 raised_active;
  ImVec4 border;
  ImVec4 text;
  ImVec4 text_muted;
  ImVec4 accent;
  ImVec4 accent_hover;
  ImVec4 accent_pressed;
  // action = "会真的让设备动作" 的主按钮（连接/烧录/发送）。
  // 用绿色 + 深色文字：白字压在 #22C55E 上只有 2.2:1，深字有 8:1。
  ImVec4 action;
  ImVec4 action_hover;
  ImVec4 action_pressed;
  ImVec4 on_action;
  ImVec4 success;
  ImVec4 warn;
  ImVec4 danger;
};

Palette palette_for(bool dark) {
  Palette p{};
  if (dark) {
    // 四层表面：bg → surface(卡片) → raised(输入框/按钮) → raised_active。
    // 层级靠"每一步都是可见的一档"，而不是四个几乎一样的灰。
    p.bg = ImVec4(0.059f, 0.071f, 0.090f, 1.0f);        // #0F1217
    p.surface = ImVec4(0.090f, 0.110f, 0.137f, 1.0f);   // #171C23
    p.raised = ImVec4(0.137f, 0.165f, 0.204f, 1.0f);    // #232A34
    p.raised_hover = ImVec4(0.173f, 0.208f, 0.255f, 1.0f);
    p.raised_active = ImVec4(0.212f, 0.251f, 0.302f, 1.0f);
    p.border = ImVec4(0.196f, 0.227f, 0.271f, 1.0f);    // #323A45
    p.text = ImVec4(0.906f, 0.918f, 0.941f, 1.0f);
    p.text_muted = ImVec4(0.584f, 0.620f, 0.671f, 1.0f);  // #959EA9，比原来亮一档
    p.accent = ImVec4(0.318f, 0.557f, 1.000f, 1.0f);      // 选中/焦点/拖拽
    p.accent_hover = ImVec4(0.412f, 0.639f, 1.000f, 1.0f);
    p.accent_pressed = ImVec4(0.227f, 0.447f, 0.851f, 1.0f);
    p.action = ImVec4(0.133f, 0.773f, 0.369f, 1.0f);      // #22C55E
    p.action_hover = ImVec4(0.196f, 0.831f, 0.443f, 1.0f);
    p.action_pressed = ImVec4(0.086f, 0.639f, 0.294f, 1.0f);
    p.on_action = ImVec4(0.031f, 0.078f, 0.051f, 1.0f);   // #08140D
    p.success = ImVec4(0.208f, 0.753f, 0.541f, 1.0f);
    p.warn = ImVec4(0.918f, 0.702f, 0.153f, 1.0f);
    p.danger = ImVec4(0.941f, 0.325f, 0.325f, 1.0f);
  } else {
    p.bg = ImVec4(0.910f, 0.922f, 0.941f, 1.0f);        // #E8EBF0
    p.surface = ImVec4(1.000f, 1.000f, 1.000f, 1.0f);
    p.raised = ImVec4(0.949f, 0.961f, 0.976f, 1.0f);    // #F2F5F9
    p.raised_hover = ImVec4(0.902f, 0.922f, 0.949f, 1.0f);
    p.raised_active = ImVec4(0.851f, 0.878f, 0.914f, 1.0f);
    p.border = ImVec4(0.831f, 0.851f, 0.882f, 1.0f);    // #D4D9E1
    p.text = ImVec4(0.086f, 0.110f, 0.145f, 1.0f);
    p.text_muted = ImVec4(0.361f, 0.400f, 0.451f, 1.0f);  // #5C6673
    p.accent = ImVec4(0.145f, 0.435f, 0.878f, 1.0f);
    p.accent_hover = ImVec4(0.216f, 0.518f, 0.941f, 1.0f);
    p.accent_pressed = ImVec4(0.106f, 0.357f, 0.749f, 1.0f);
    p.action = ImVec4(0.086f, 0.639f, 0.290f, 1.0f);      // #16A34A
    p.action_hover = ImVec4(0.133f, 0.773f, 0.369f, 1.0f);
    p.action_pressed = ImVec4(0.063f, 0.502f, 0.235f, 1.0f);
    p.on_action = ImVec4(0.024f, 0.071f, 0.043f, 1.0f);
    p.success = ImVec4(0.129f, 0.596f, 0.412f, 1.0f);
    p.warn = ImVec4(0.729f, 0.541f, 0.075f, 1.0f);
    p.danger = ImVec4(0.851f, 0.176f, 0.125f, 1.0f);
  }
  return p;
}

Palette g_pal = palette_for(true);

// 空停靠区提示窗口的名字标记：出现在窗口名里就说明"这不是用户的面板"。
constexpr const char* kDockHintMarker = "###dock_hint_";

void apply_style_metrics(ImGuiStyle& s) {
  // 禁用态文字太淡会导致浅色主题下按钮“看不见”，统一抬到 0.72。
  s.DisabledAlpha = 0.72f;
  s.WindowRounding = 10.0f;
  s.ChildRounding = 8.0f;
  s.FrameRounding = 6.0f;
  s.PopupRounding = 10.0f;
  s.GrabRounding = 3.0f;
  s.TabRounding = 7.0f;
  s.ScrollbarRounding = 8.0f;

  s.WindowPadding = ImVec2(12, 10);
  // 密度：调试工具一屏要放得下更多行信息。控件高 ~28px、行距 ~34px，
  // 比"设置页"式的 30/37 紧一档，但仍留出不会被点错的缝隙。
  s.FramePadding = ImVec2(9, 6);
  s.CellPadding = ImVec2(8, 4);
  s.ItemSpacing = ImVec2(8, 6);
  s.ItemInnerSpacing = ImVec2(7, 5);
  s.IndentSpacing = 16.0f;
  s.ScrollbarSize = 13.0f;
  s.GrabMinSize = 12.0f;

  // 卡片保留 1px 边框：四层表面之间的差值在小尺寸屏幕上不够撑起"面的边界"。
  // 窗口本身仍无边框（否则整个应用像 90 年代 Win32 程序）。
  s.WindowBorderSize = 0.0f;
  s.ChildBorderSize = 1.0f;
  // 输入框必须有 1px 边框：全无边框时浅色主题下输入框和卡片底色几乎一样，
  // 用户根本看不出"这里能输入"。
  s.FrameBorderSize = 1.0f;
  s.PopupBorderSize = 1.0f;
  s.TabBarBorderSize = 0.0f;
  s.TabBarOverlineSize = 2.0f;
  // 5px：3px 的分隔条没有任何视觉提示时几乎抓不住（实测要试 5~10 次才点中一次）。
  s.DockingSeparatorSize = 5.0f;
  s.SeparatorTextBorderSize = 1.0f;
  s.SeparatorTextPadding = ImVec2(0, 7);
  s.SeparatorTextAlign = ImVec2(0.0f, 0.5f);
  s.WindowMenuButtonPosition = ImGuiDir_None;
  s.TableAngledHeadersAngle = 0.0f;
}

void apply_style_colors(ImGuiStyle& s, bool dark) {
  const Palette p = palette_for(dark);
  ImVec4* c = s.Colors;
  c[ImGuiCol_Text] = p.text;
  c[ImGuiCol_TextDisabled] = p.text_muted;
  c[ImGuiCol_WindowBg] = p.bg;
  c[ImGuiCol_ChildBg] = p.surface;
  c[ImGuiCol_PopupBg] = dark ? ImVec4(0.098f, 0.110f, 0.133f, 1.0f) : p.surface;
  c[ImGuiCol_Border] = p.border;
  c[ImGuiCol_BorderShadow] = ImVec4(0, 0, 0, 0);

  // 浅色主题下输入框用比卡片更沉的灰；深色主题沿用 raised 就好。
  c[ImGuiCol_FrameBg] = dark ? p.raised : ImVec4(0.898f, 0.910f, 0.929f, 1.0f);
  c[ImGuiCol_FrameBgHovered] = p.raised_hover;
  c[ImGuiCol_FrameBgActive] = p.raised_active;

  c[ImGuiCol_TitleBg] = p.bg;
  c[ImGuiCol_TitleBgActive] = p.bg;
  c[ImGuiCol_TitleBgCollapsed] = p.bg;
  c[ImGuiCol_MenuBarBg] = p.surface;

  c[ImGuiCol_ScrollbarBg] = ImVec4(0, 0, 0, 0);
  c[ImGuiCol_ScrollbarGrab] = dark ? ImVec4(0.239f, 0.263f, 0.310f, 1.0f)
                                   : ImVec4(0.784f, 0.804f, 0.839f, 1.0f);
  c[ImGuiCol_ScrollbarGrabHovered] = dark ? ImVec4(0.310f, 0.341f, 0.400f, 1.0f)
                                          : ImVec4(0.706f, 0.733f, 0.776f, 1.0f);
  c[ImGuiCol_ScrollbarGrabActive] = p.accent;

  c[ImGuiCol_CheckMark] = p.accent;
  c[ImGuiCol_SliderGrab] = p.accent;
  c[ImGuiCol_SliderGrabActive] = p.accent_hover;

  c[ImGuiCol_Button] = p.raised;
  c[ImGuiCol_ButtonHovered] = p.raised_hover;
  c[ImGuiCol_ButtonActive] = p.raised_active;

  // 选中态（下拉高亮、树节点、列表行）用很淡的强调色，避免整屏发光。
  c[ImGuiCol_Header] = ImVec4(p.accent.x, p.accent.y, p.accent.z, dark ? 0.22f : 0.16f);
  c[ImGuiCol_HeaderHovered] = ImVec4(p.accent.x, p.accent.y, p.accent.z, dark ? 0.32f : 0.24f);
  c[ImGuiCol_HeaderActive] = ImVec4(p.accent.x, p.accent.y, p.accent.z, dark ? 0.42f : 0.32f);

  c[ImGuiCol_Separator] = p.border;
  c[ImGuiCol_SeparatorHovered] = p.accent;
  c[ImGuiCol_SeparatorActive] = p.accent;

  // 停靠分隔条的 hover/active 颜色由 imgui 用 ResizeGripHovered/Active 覆盖
  // （imgui.cpp 里对根节点 PushStyleColor 换成这两个），所以想让它有反馈必须调这里：
  // 0.35 的透明度在深色底上几乎看不见，改成实色。
  c[ImGuiCol_ResizeGrip] = ImVec4(0, 0, 0, 0);
  c[ImGuiCol_ResizeGripHovered] = ImVec4(p.accent.x, p.accent.y, p.accent.z, 0.80f);
  c[ImGuiCol_ResizeGripActive] = p.accent;

  c[ImGuiCol_Tab] = dark ? ImVec4(0.086f, 0.098f, 0.118f, 1.0f) : ImVec4(0.925f, 0.937f, 0.953f, 1.0f);
  c[ImGuiCol_TabHovered] = ImVec4(p.accent.x, p.accent.y, p.accent.z, 0.35f);
  c[ImGuiCol_TabSelected] = p.surface;
  c[ImGuiCol_TabSelectedOverline] = p.accent;
  c[ImGuiCol_TabDimmed] = c[ImGuiCol_Tab];
  c[ImGuiCol_TabDimmedSelected] = p.surface;
  c[ImGuiCol_TabDimmedSelectedOverline] = ImVec4(p.accent.x, p.accent.y, p.accent.z, 0.35f);

  c[ImGuiCol_DockingPreview] = ImVec4(p.accent.x, p.accent.y, p.accent.z, 0.55f);
  c[ImGuiCol_DockingEmptyBg] = p.bg;

  c[ImGuiCol_PlotLines] = p.accent;
  c[ImGuiCol_PlotLinesHovered] = p.accent_hover;
  c[ImGuiCol_PlotHistogram] = p.accent;
  c[ImGuiCol_PlotHistogramHovered] = p.accent_hover;

  c[ImGuiCol_TableHeaderBg] = dark ? ImVec4(0.098f, 0.110f, 0.133f, 1.0f) : p.raised;
  c[ImGuiCol_TableBorderStrong] = p.border;
  c[ImGuiCol_TableBorderLight] = ImVec4(p.border.x, p.border.y, p.border.z, 0.6f);
  c[ImGuiCol_TableRowBg] = ImVec4(0, 0, 0, 0);
  c[ImGuiCol_TableRowBgAlt] = dark ? ImVec4(1, 1, 1, 0.018f) : ImVec4(0, 0, 0, 0.022f);

  c[ImGuiCol_TextSelectedBg] = ImVec4(p.accent.x, p.accent.y, p.accent.z, 0.35f);
  c[ImGuiCol_DragDropTarget] = p.accent;
  c[ImGuiCol_NavCursor] = p.accent;
  c[ImGuiCol_NavWindowingHighlight] = ImVec4(1, 1, 1, 0.7f);
  c[ImGuiCol_NavWindowingDimBg] = ImVec4(0, 0, 0, 0.35f);
  c[ImGuiCol_ModalWindowDimBg] = ImVec4(0, 0, 0, 0.45f);
}

void apply_plot_style(bool dark) {
  const Palette p = palette_for(dark);
  ImPlotStyle& s = ImPlot::GetStyle();
  s.Colors[ImPlotCol_FrameBg] = ImVec4(0, 0, 0, 0);
  s.Colors[ImPlotCol_PlotBg] = dark ? ImVec4(0.067f, 0.078f, 0.094f, 1.0f) : ImVec4(0.976f, 0.980f, 0.988f, 1.0f);
  s.Colors[ImPlotCol_PlotBorder] = p.border;
  s.Colors[ImPlotCol_Line] = p.accent;
  s.Colors[ImPlotCol_Fill] = ImVec4(p.accent.x, p.accent.y, p.accent.z, 0.20f);
  s.Colors[ImPlotCol_AxisText] = p.text_muted;
  s.Colors[ImPlotCol_AxisGrid] = ImVec4(p.text_muted.x, p.text_muted.y, p.text_muted.z, dark ? 0.16f : 0.22f);
  s.Colors[ImPlotCol_AxisTick] = p.text_muted;
  s.Colors[ImPlotCol_LegendBg] = ImVec4(0, 0, 0, 0);
  s.Colors[ImPlotCol_LegendText] = p.text;
  s.Colors[ImPlotCol_TitleText] = p.text;
  s.Colors[ImPlotCol_InlayText] = p.text;
  s.Colors[ImPlotCol_Selection] = ImVec4(p.accent.x, p.accent.y, p.accent.z, 0.25f);
  s.PlotPadding = ImVec2(8, 8);
  s.LegendPadding = ImVec2(8, 6);
  s.LineWeight = 1.6f;
  ImPlot::SetNextMarkerStyle(ImPlotMarker_Circle);
}

// ---- 小部件 ---------------------------------------------------------------
// 这些是"卡片化"界面的积木：分节标题、状态徽章、主/次按钮、键值行。
// 全部只依赖 palette，所以深浅两套主题自动成立。

void text_muted(const char* text) {
  ImGui::PushStyleColor(ImGuiCol_Text, g_pal.text_muted);
  ImGui::TextUnformatted(text);
  ImGui::PopStyleColor();
}

void section_header(const char* text) {
  ImGui::Spacing();
  ImGui::PushStyleColor(ImGuiCol_Text, g_pal.text_muted);
  ImGui::TextUnformatted(text);
  ImGui::PopStyleColor();
  ImGui::PushStyleColor(ImGuiCol_Separator, g_pal.border);
  ImGui::Separator();
  ImGui::PopStyleColor();
  ImGui::Spacing();
}

void space(float h) {
  if (h > 0.0f) {
    ImGui::Dummy(ImVec2(0.0f, h));
  }
}

// RTT 行首时间戳：[HH:MM:SS.mmm]
std::string rtt_time_stamp() {
  using namespace std::chrono;
  const auto now = system_clock::now();
  const auto ms = duration_cast<milliseconds>(now.time_since_epoch()) % 1000;
  const std::time_t tt = system_clock::to_time_t(now);
  std::tm tm_buf{};
#if defined(_WIN32)
  localtime_s(&tm_buf, &tt);
#else
  localtime_r(&tt, &tm_buf);
#endif
  char buf[32];
  std::snprintf(buf, sizeof(buf), "[%02d:%02d:%02d.%03d]", tm_buf.tm_hour, tm_buf.tm_min,
                tm_buf.tm_sec, static_cast<int>(ms.count()));
  return buf;
}

// 把一段 RTT 数据追加到显示缓冲：可选行首时间戳、可选十六进制转储。
// 十六进制模式下按 16 字节一行，方便看协议包里的字段边界。
void append_rtt_chunk(std::string& dst, const std::string& chunk, bool ts, bool hex) {
  if (chunk.empty()) return;
  if (hex) {
    static const char* kDigits = "0123456789ABCDEF";
    bool line_start = dst.empty() || dst.back() == '\n';
    std::size_t i = 0;
    while (i < chunk.size()) {
      if (line_start && ts) {
        dst += rtt_time_stamp();
        dst += ' ';
      }
      line_start = false;
      const std::size_t n = std::min<std::size_t>(16, chunk.size() - i);
      for (std::size_t k = 0; k < n; ++k) {
        const unsigned char c = static_cast<unsigned char>(chunk[i + k]);
        dst.push_back(kDigits[c >> 4]);
        dst.push_back(kDigits[c & 0x0F]);
        dst.push_back(' ');
      }
      dst.push_back('\n');
      line_start = true;
      i += n;
    }
    return;
  }
  bool line_start = dst.empty() || dst.back() == '\n';
  for (char c : chunk) {
    if (line_start && ts) {
      dst += rtt_time_stamp();
      dst += ' ';
      line_start = false;
    }
    dst.push_back(c);
    if (c == '\n') line_start = true;
  }
}

std::string format_hex32(std::uint32_t value) {
  char buf[16]{};
  std::snprintf(buf, sizeof(buf), "0x%08X", value);
  return std::string(buf);
}

// 状态徽章：圆角小胶囊 + 圆点 + 文字。
void status_pill(const char* text, const ImVec4& color) {
  ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(color.x, color.y, color.z, 0.14f));
  ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 20.0f);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(10.0f, 4.0f));
  const ImVec2 text_size = ImGui::CalcTextSize(text);
  ImGui::BeginChild("##pill", ImVec2(text_size.x + 34.0f, text_size.y + 8.0f), ImGuiChildFlags_None,
                    ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
  const ImVec2 start = ImGui::GetCursorScreenPos();
  ImDrawList* dl = ImGui::GetWindowDrawList();
  const float cy = start.y + text_size.y * 0.5f + 4.0f;
  dl->AddCircleFilled(ImVec2(start.x + 5.0f, cy), 3.5f, ImGui::GetColorU32(color));
  ImGui::SetCursorScreenPos(ImVec2(start.x + 15.0f, start.y + 4.0f));
  ImGui::PushStyleColor(ImGuiCol_Text, color);
  ImGui::TextUnformatted(text);
  ImGui::PopStyleColor();
  ImGui::EndChild();
  ImGui::PopStyleVar(2);
  ImGui::PopStyleColor();
}

// ---- 图标 -----------------------------------------------------------------
// 不引入图标字体：这里只需要十来个图标，而 1.875× DPI 下图标字体还得单独配字号，
// 图集也会膨胀。ImDrawList 直接画矢量，任意缩放都锐利，和文字同一套语义色。
enum class Icon {
  None,
  Plug,      // 连接
  Bolt,      // 烧录
  Folder,    // 浏览 / 文件
  Refresh,   // 刷新
  Send,      // 发送
  Trash,     // 清空
  Copy,      // 复制
  Download,  // 仅下载 / 导出
  Save,      // 保存日志
  Chart,     // 波形
  Wave,      // 空状态：波形
  Search,    // 搜索
  Info,      // 空状态：提示
  Play,      // 启动监视
  Stop,      // 停止监视
  X,         // 断开 / 关闭
};

void draw_icon(ImDrawList* dl, Icon icon, ImVec2 center, float size, ImU32 color) {
  if (dl == nullptr || icon == Icon::None) {
    return;
  }
  const float h = size * 0.5f;
  const float lw = std::max(1.3f, size * 0.10f);
  auto P = [&](float x, float y) { return ImVec2(center.x + x * h, center.y + y * h); };
  switch (icon) {
    case Icon::Plug: {
      // 插头：两个插脚 + 圆角本体 + 线缆
      dl->PathLineTo(P(-0.34f, -0.28f));
      dl->PathLineTo(P(0.20f, -0.28f));
      dl->PathLineTo(P(0.20f, 0.30f));
      dl->PathLineTo(P(-0.34f, 0.30f));
      dl->PathStroke(color, ImDrawFlags_Closed, lw);
      dl->AddLine(P(-0.22f, -0.28f), P(-0.22f, -0.68f), color, lw);
      dl->AddLine(P(0.08f, -0.28f), P(0.08f, -0.68f), color, lw);
      dl->AddLine(P(0.20f, 0.02f), P(0.66f, 0.02f), color, lw);
      break;
    }
    case Icon::Bolt: {
      const ImVec2 pts[] = {P(0.12f, -0.86f), P(-0.44f, 0.06f), P(-0.02f, 0.06f),
                            P(-0.14f, 0.86f), P(0.46f, -0.10f), P(0.02f, -0.10f)};
      dl->AddConvexPolyFilled(pts, 6, color);
      break;
    }
    case Icon::Folder: {
      dl->PathLineTo(P(-0.74f, 0.52f));
      dl->PathLineTo(P(-0.74f, -0.34f));
      dl->PathLineTo(P(-0.14f, -0.34f));
      dl->PathLineTo(P(-0.02f, -0.54f));
      dl->PathLineTo(P(0.40f, -0.54f));
      dl->PathLineTo(P(0.50f, -0.34f));
      dl->PathLineTo(P(0.74f, -0.34f));
      dl->PathLineTo(P(0.74f, 0.52f));
      dl->PathStroke(color, ImDrawFlags_Closed, lw);
      break;
    }
    case Icon::Refresh: {
      dl->PathArcTo(center, h * 0.62f, 0.55f, 5.70f, 24);
      dl->PathStroke(color, 0, lw);
      dl->AddTriangleFilled(P(0.66f, -0.62f), P(0.20f, -0.52f), P(0.58f, -0.12f), color);
      break;
    }
    case Icon::Send: {
      const ImVec2 pts[] = {P(0.80f, -0.66f), P(-0.76f, 0.02f), P(-0.08f, 0.20f)};
      dl->AddConvexPolyFilled(pts, 3, color);
      dl->AddLine(P(0.80f, -0.66f), P(-0.08f, 0.20f), color, lw * 0.8f);
      dl->AddLine(P(-0.08f, 0.20f), P(-0.02f, 0.72f), color, lw);
      break;
    }
    case Icon::Trash: {
      dl->AddLine(P(-0.62f, -0.42f), P(0.62f, -0.42f), color, lw);
      dl->AddLine(P(-0.20f, -0.42f), P(-0.20f, -0.70f), color, lw);
      dl->AddLine(P(0.20f, -0.42f), P(0.20f, -0.70f), color, lw);
      dl->AddLine(P(-0.20f, -0.70f), P(0.20f, -0.70f), color, lw);
      dl->PathLineTo(P(-0.44f, -0.42f));
      dl->PathLineTo(P(-0.34f, 0.66f));
      dl->PathLineTo(P(0.34f, 0.66f));
      dl->PathLineTo(P(0.44f, -0.42f));
      dl->PathStroke(color, 0, lw);
      dl->AddLine(P(-0.10f, -0.18f), P(-0.10f, 0.40f), color, lw * 0.8f);
      dl->AddLine(P(0.10f, -0.18f), P(0.10f, 0.40f), color, lw * 0.8f);
      break;
    }
    case Icon::Copy: {
      dl->AddRect(P(-0.70f, -0.62f), P(0.18f, 0.30f), color, h * 0.16f, 0, lw);
      dl->AddRect(P(-0.18f, -0.30f), P(0.70f, 0.62f), color, h * 0.16f, 0, lw);
      break;
    }
    case Icon::Download: {
      dl->AddLine(P(0.0f, -0.66f), P(0.0f, 0.20f), color, lw);
      dl->AddLine(P(-0.36f, -0.14f), P(0.0f, 0.22f), color, lw);
      dl->AddLine(P(0.36f, -0.14f), P(0.0f, 0.22f), color, lw);
      dl->PathLineTo(P(-0.62f, 0.30f));
      dl->PathLineTo(P(-0.62f, 0.64f));
      dl->PathLineTo(P(0.62f, 0.64f));
      dl->PathLineTo(P(0.62f, 0.30f));
      dl->PathStroke(color, 0, lw);
      break;
    }
    case Icon::Save: {
      dl->AddRect(P(-0.62f, -0.62f), P(0.62f, 0.62f), color, h * 0.14f, 0, lw);
      dl->AddRectFilled(P(-0.28f, -0.62f), P(0.28f, -0.18f), color, h * 0.06f);
      dl->AddRect(P(-0.34f, 0.16f), P(0.34f, 0.62f), color, h * 0.06f, 0, lw * 0.8f);
      break;
    }
    case Icon::Chart: {
      dl->AddLine(P(-0.68f, 0.62f), P(0.68f, 0.62f), color, lw);
      dl->AddLine(P(-0.68f, 0.62f), P(-0.68f, -0.62f), color, lw);
      const ImVec2 pts[] = {P(-0.40f, 0.30f), P(-0.10f, -0.12f), P(0.16f, 0.14f), P(0.56f, -0.46f)};
      dl->AddPolyline(pts, 4, color, 0, lw);
      break;
    }
    case Icon::Wave: {
      const ImVec2 pts[] = {P(-0.78f, 0.0f),  P(-0.46f, -0.52f), P(-0.14f, 0.52f),
                            P(0.18f, -0.52f), P(0.50f, 0.52f),  P(0.78f, 0.0f)};
      dl->AddPolyline(pts, 6, color, 0, lw);
      break;
    }
    case Icon::Search: {
      dl->AddCircle(P(-0.10f, -0.10f), h * 0.50f, color, 20, lw);
      dl->AddLine(P(0.26f, 0.26f), P(0.70f, 0.70f), color, lw);
      break;
    }
    case Icon::Info: {
      dl->AddCircle(center, h * 0.72f, color, 24, lw);
      dl->AddLine(P(0.0f, -0.10f), P(0.0f, 0.42f), color, lw);
      dl->AddCircleFilled(P(0.0f, -0.44f), lw * 0.9f, color);
      break;
    }
    case Icon::Play: {
      const ImVec2 pts[] = {P(-0.52f, -0.62f), P(0.62f, 0.0f), P(-0.52f, 0.62f)};
      dl->AddConvexPolyFilled(pts, 3, color);
      break;
    }
    case Icon::Stop: {
      dl->AddRectFilled(P(-0.52f, -0.52f), P(0.52f, 0.52f), color, h * 0.14f);
      break;
    }
    case Icon::X: {
      dl->AddLine(P(-0.54f, -0.54f), P(0.54f, 0.54f), color, lw);
      dl->AddLine(P(0.54f, -0.54f), P(-0.54f, 0.54f), color, lw);
      break;
    }
    default: {
      break;
    }
  }
}

void text_small(const char* text) {
  if (g_font_small != nullptr) {
    ImGui::PushFont(g_font_small);
  }
  ImGui::PushStyleColor(ImGuiCol_Text, g_pal.text_muted);
  ImGui::TextUnformatted(text);
  ImGui::PopStyleColor();
  if (g_font_small != nullptr) {
    ImGui::PopFont();
  }
}

// ---- 按钮 -----------------------------------------------------------------
// 统一走一个自绘实现：图标 + 文字居中成组，禁用态跟随 style.Alpha 自然变淡，
// 三种语义色（action / neutral / danger）只是配色参数不同。
struct ButtonColors {
  ImVec4 bg;
  ImVec4 bg_hover;
  ImVec4 bg_active;
  ImVec4 fg;
  bool border;
};

bool draw_button(const char* id, Icon icon, const char* label, const ImVec2& size,
                 const ButtonColors& bc) {
  const ImGuiStyle& st = ImGui::GetStyle();
  const float alpha = st.Alpha;
  const float h = (size.y > 0.0f) ? size.y : ImGui::GetFrameHeight();
  const float icon_sz = ImGui::GetFontSize() * 0.95f;
  const bool has_icon = (icon != Icon::None);
  // 标签以 "##" 开头表示"只要图标"，ID 与显示文本分开（imgui 的隐藏标签约定）。
  const bool has_text = label != nullptr && label[0] != '\0' &&
                        !(label[0] == '#' && label[1] == '#');
  const ImVec2 ts = has_text ? ImGui::CalcTextSize(label) : ImVec2(0.0f, 0.0f);
  const float gap = (has_icon && has_text) ? 7.0f : 0.0f;
  const float group_w = (has_icon ? icon_sz : 0.0f) + (has_text ? gap + ts.x : 0.0f);
  float w = size.x;
  if (w <= 0.0f) {
    w = std::max(has_text ? 72.0f : h, group_w + st.FramePadding.x * 2.0f + 8.0f);
  }
  const ImVec2 pos = ImGui::GetCursorScreenPos();
  ImGui::InvisibleButton(id, ImVec2(w, h));
  const bool hovered = ImGui::IsItemHovered();
  const bool held = ImGui::IsItemActive();
  const bool clicked = ImGui::IsItemClicked();
  // imgui 1.91.6 没有 IsItemEnabled()；BeginDisabled 会把 style.Alpha 乘上
  // DisabledAlpha，所以 Alpha < 1 就等于"当前在禁用上下文里"。
  const bool disabled = ImGui::GetStyle().Alpha < 0.999f;

  ImDrawList* dl = ImGui::GetWindowDrawList();
  ImVec4 bg = held ? bc.bg_active : (hovered ? bc.bg_hover : bc.bg);
  bg.w *= alpha;
  const ImU32 bg_u32 = ImGui::GetColorU32(bg);
  const ImU32 fg_u32 =
      ImGui::GetColorU32(ImVec4(bc.fg.x, bc.fg.y, bc.fg.z, bc.fg.w * alpha));
  dl->AddRectFilled(pos, ImVec2(pos.x + w, pos.y + h), bg_u32, st.FrameRounding);
  if (bc.border && !disabled) {
    dl->AddRect(pos, ImVec2(pos.x + w, pos.y + h),
                ImGui::GetColorU32(ImVec4(g_pal.border.x, g_pal.border.y, g_pal.border.z, alpha)),
                st.FrameRounding);
  }
  float x = pos.x + (w - group_w) * 0.5f;
  if (has_icon) {
    draw_icon(dl, icon, ImVec2(x + icon_sz * 0.5f, pos.y + h * 0.5f), icon_sz, fg_u32);
    x += icon_sz + gap;
  }
  if (has_text) {
    dl->AddText(ImVec2(x, pos.y + (h - ts.y) * 0.5f), fg_u32, label);
  }
  return clicked;
}

// 主按钮：会真的让设备动作（连接 / 烧录 / 发送）。绿色底 + 深色字。
bool primary_button(const char* label, const ImVec2& size = ImVec2(0.0f, 0.0f),
                    Icon icon = Icon::None) {
  ImGui::PushID(label);
  const ButtonColors bc{g_pal.action, g_pal.action_hover, g_pal.action_pressed, g_pal.on_action,
                        false};
  const bool clicked = draw_button("##primary", icon, label, size, bc);
  ImGui::PopID();
  return clicked;
}

// 次按钮：选择/浏览/复制这类不改设备状态的动作。
bool secondary_button(const char* label, const ImVec2& size = ImVec2(0.0f, 0.0f),
                      Icon icon = Icon::None) {
  ImGui::PushID(label);
  const ButtonColors bc{g_pal.raised, g_pal.raised_hover, g_pal.raised_active, g_pal.text, true};
  const bool clicked = draw_button("##secondary", icon, label, size, bc);
  ImGui::PopID();
  return clicked;
}

// 危险按钮：清空/断开/删除。静态是中性色，悬停才变红。
bool danger_button(const char* label, const ImVec2& size = ImVec2(0.0f, 0.0f),
                   Icon icon = Icon::None) {
  ImGui::PushID(label);
  const ButtonColors bc{g_pal.raised, ImVec4(g_pal.danger.x, g_pal.danger.y, g_pal.danger.z, 0.85f),
                        g_pal.danger, g_pal.text, true};
  const bool clicked = draw_button("##danger", icon, label, size, bc);
  ImGui::PopID();
  return clicked;
}

// 路径省略：优先保住"文件名 + 上一级目录"，从最左边按整段删，避免出现
// "…rdparty_vesc\bldc\buil" 这种从词中间断开的残句。
std::string elide_path(const std::string& text, float max_w) {
  if (ImGui::CalcTextSize(text.c_str()).x <= max_w) {
    return text;
  }
  auto fits = [&](const std::string& s) {
    return ImGui::CalcTextSize(s.c_str()).x <= max_w;
  };
  std::vector<std::string> parts;
  std::string cur;
  for (char ch : text) {
    if (ch == '\\' || ch == '/') {
      parts.push_back(cur);
      cur.clear();
    } else {
      cur.push_back(ch);
    }
  }
  parts.push_back(cur);
  if (parts.size() >= 2) {
    // 从最后一级往上加，保留"能放下"的最长尾巴，前缀统一用 "…\"。
    std::string tail = parts.back();
    std::string best = "…\\" + tail;
    for (std::size_t i = parts.size() - 1; i > 0; --i) {
      const std::string cand = "…\\" + parts[i - 1] + "\\" + tail;
      if (!fits(cand)) {
        break;
      }
      best = cand;
      tail = parts[i - 1] + "\\" + tail;
    }
    if (fits(best)) {
      return best;
    }
    // 文件名本身就超宽：从左边删到放得下。
    std::string shown = best;
    while (shown.size() > 4 && !fits(shown)) {
      shown.erase(0, 1);
    }
    return shown;
  }
  std::string shown = text;
  while (shown.size() > 4 && !fits("…" + shown)) {
    shown.erase(0, 1);
  }
  return "…" + shown;
}

// 键值行：左边灰色标签，右边右对齐的值，超宽省略并在悬浮时给全文。
void kv_row(const char* key, const std::string& value) {
  const ImGuiStyle& style = ImGui::GetStyle();
  const float avail = ImGui::GetContentRegionAvail().x;
  ImGui::PushStyleColor(ImGuiCol_Text, g_pal.text_muted);
  ImGui::TextUnformatted(key);
  ImGui::PopStyleColor();
  ImGui::SameLine();
  const float key_w = ImGui::CalcTextSize(key).x + style.ItemSpacing.x * 2.0f;
  // 留 10px 余量：CalcTextSize 与真实绘制之间有零点几像素差，不留就会被卡片右边裁掉。
  const float value_w = std::max(40.0f, avail - key_w - 10.0f);
  const std::string shown = elide_path(value, value_w);
  ImGui::SetCursorPosX(ImGui::GetCursorPosX() + value_w -
                       ImGui::CalcTextSize(shown.c_str()).x);
  ImGui::PushStyleColor(ImGuiCol_Text, g_pal.text);
  ImGui::TextUnformatted(shown.c_str());
  ImGui::PopStyleColor();
  if (!shown.empty() && shown != value) {
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip("%s", value.c_str());
    }
  }
}

// 空状态：图标 + 一句"现在是什么状态" + 可选的一句下一步动作。
// 返回 action 被点击。
bool empty_hint(Icon icon, const char* title, const char* subtitle, const char* action_label,
                Icon action_icon = Icon::None) {
  const ImGuiStyle& style = ImGui::GetStyle();
  const ImVec2 avail = ImGui::GetContentRegionAvail();
  const ImVec2 base = ImGui::GetCursorPos();
  const float icon_sz = 26.0f;
  const float title_h = ImGui::GetTextLineHeight();
  const float sub_h = (g_font_small != nullptr) ? ImGui::GetFontSize() * 0.86f : title_h;
  const float block = icon_sz + 9.0f + title_h + (subtitle != nullptr ? 3.0f + sub_h : 0.0f) +
                      (action_label != nullptr ? 12.0f + ImGui::GetFrameHeight() : 0.0f);
  if (avail.y < block + 8.0f) {
    return false;  // 面板太矮，宁可不画，也不要把按钮挤出可视区
  }
  float y = base.y + std::max(4.0f, (avail.y - block) * 0.38f);
  bool clicked = false;

  const ImVec2 icon_pos = ImGui::GetCursorScreenPos();
  draw_icon(ImGui::GetWindowDrawList(), icon,
            ImVec2(icon_pos.x + avail.x * 0.5f, icon_pos.y + icon_sz * 0.5f + y - base.y),
            icon_sz,
            ImGui::GetColorU32(ImVec4(g_pal.text_muted.x, g_pal.text_muted.y, g_pal.text_muted.z, 0.45f)));
  ImGui::SetCursorPos(ImVec2(base.x, y));
  ImGui::Dummy(ImVec2(avail.x, icon_sz));
  y += icon_sz + 9.0f;

  const float title_w = ImGui::CalcTextSize(title).x;
  // 标题比面板还宽时也要从左边开始画：否则 x 变负，左边几个字会被裁掉。
  ImGui::SetCursorPos(ImVec2(base.x + std::max(0.0f, (avail.x - title_w) * 0.5f), y));
  ImGui::PushStyleColor(ImGuiCol_Text, g_pal.text_muted);
  ImGui::TextUnformatted(title);
  ImGui::PopStyleColor();
  y += title_h + 3.0f;

  if (subtitle != nullptr) {
    if (g_font_small != nullptr) {
      ImGui::PushFont(g_font_small);
    }
    const float wrap_w = std::max(60.0f, avail.x - 12.0f);
    const float sub_w = ImGui::CalcTextSize(subtitle, nullptr, false, wrap_w).x;
    ImGui::SetCursorPos(ImVec2(base.x + std::max(0.0f, (avail.x - sub_w) * 0.5f), y));
    ImGui::PushTextWrapPos(base.x + wrap_w);
    ImGui::PushStyleColor(ImGuiCol_Text,
                          ImVec4(g_pal.text_muted.x, g_pal.text_muted.y, g_pal.text_muted.z, 0.85f));
    ImGui::TextUnformatted(subtitle);
    ImGui::PopStyleColor();
    ImGui::PopTextWrapPos();
    if (g_font_small != nullptr) {
      ImGui::PopFont();
    }
    y += sub_h + 12.0f;
  }

  if (action_label != nullptr) {
    const ImGuiStyle& s2 = ImGui::GetStyle();
    const float icon_w = (action_icon != Icon::None) ? ImGui::GetFontSize() * 0.95f + 7.0f : 0.0f;
    const float w = ImGui::CalcTextSize(action_label).x + icon_w + s2.FramePadding.x * 2.0f + 8.0f;
    ImGui::SetCursorPos(ImVec2(base.x + (avail.x - w) * 0.5f, y));
    clicked = secondary_button(action_label, ImVec2(w, 0.0f), action_icon);
  }
  ImGui::SetCursorPos(ImVec2(base.x, base.y + avail.y));
  return clicked;
}

// 卡片：带 1px 边框、圆角、surface 底色的分组容器。
// 注意：BeginChild 的 size.y<=0 表示"占满剩余空间"；要"贴合内容高度"必须显式带上
// ImGuiChildFlags_AutoResizeY，否则每张卡片都会把剩下的高度吃掉、后面的内容全被裁掉。
void begin_card(const char* id, float height, ImGuiWindowFlags flags = 0) {
  ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 10.0f);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(12, 10));
  ImGui::PushStyleColor(ImGuiCol_ChildBg, g_pal.surface);
  ImGui::PushStyleColor(ImGuiCol_Border, g_pal.border);
  ImGui::BeginChild(id, ImVec2(0.0f, height), ImGuiChildFlags_AutoResizeY,
                    flags | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
}
void end_card() {
  ImGui::EndChild();
  ImGui::PopStyleColor(2);
  ImGui::PopStyleVar(2);
}

}  // namespace

void App::apply_theme() {
  ImGuiStyle& s = ImGui::GetStyle();
  if (!g_base_style_ready) {
    g_base_style = s;
    g_base_style_ready = true;
  }
  s = g_base_style;
  const bool dark = (theme_idx_ == 0);
  g_pal = palette_for(dark);
  ImGui::StyleColorsDark(&s);  // 先把所有颜色字段填满（含新增的），再统一覆盖
  apply_style_metrics(s);
  apply_style_colors(s, dark);
  apply_plot_style(dark);
  // 缩放放在最后一步，且基于基准样式，所以重复调用 apply_theme() 不会叠乘。
  if (ui_scale_ > 1.01f) {
    s.ScaleAllSizes(ui_scale_);
    ImPlotStyle& ps = ImPlot::GetStyle();
    ps.PlotPadding.x *= ui_scale_;
    ps.PlotPadding.y *= ui_scale_;
    ps.LegendPadding.x *= ui_scale_;
    ps.LegendPadding.y *= ui_scale_;
    ps.LineWeight *= ui_scale_;
    ps.MarkerSize *= ui_scale_;
  }
}

void App::framebuffer_clear_color(float& r, float& g, float& b) const {
  const ImVec4& bg = ImGui::GetStyle().Colors[ImGuiCol_WindowBg];
  r = bg.x;
  g = bg.y;
  b = bg.z;
}

bool App::init(GLFWwindow* window) {
  impl_ = new Impl();
  // 没有硬件也能看 RTT 面板：SIMPLEDEBUG_FAKE_RTT=1 时假装扫到两个通道
  // （配合 jlink_drv 里同名的假数据源，用来验证界面与显示选项）。
  if (std::getenv("SIMPLEDEBUG_FAKE_RTT") != nullptr) {
    // 演示/自测模式：没有探针也能把 RTT 面板跑起来（数据来自 jlink_drv 的假数据源）。
    scan_rtt_channels();
    state_ = State::Connected;
    // 徽章上别写"已连接"——没有探针，写"演示模式"才不误导。
    status_ = tr("demo_mode");
    impl_->monitor_stop = false;
    impl_->monitor_thread = std::thread(&App::Impl::monitor_loop, impl_);
    log_event("演示模式：RTT 数据来自内置假数据源（SIMPLEDEBUG_FAKE_RTT）");
  }
  impl_->project_path = default_project_path(impl_->root);
  project_set_defaults(impl_->proj, impl_->root);
  // 生成的 .jlink 脚本放配置目录，不往被调试的工程里写文件。
  impl_->generated_script = config_dir(impl_->root) / ".generated_flash.jlink";
  if (std::filesystem::exists(impl_->project_path)) {
    std::string err;
    load_project(impl_->project_path, impl_->proj, err);
  }

  // 没有工程文件、或工程里没填固件路径时，在 <repo>/build 里找最新的 .elf/.hex 预填。
  // 只填空位，绝不覆盖用户已经填好的路径。--root 指到固件工程时基本就能直接连。
  if (impl_->proj.elf.empty() || impl_->proj.hex.empty()) {
    auto newest_with_ext = [](const std::filesystem::path& dir,
                              const char* ext) -> std::filesystem::path {
      std::error_code ec;
      std::filesystem::path best;
      std::filesystem::file_time_type best_time{};
      if (!std::filesystem::is_directory(dir, ec)) {
        return best;
      }
      for (std::filesystem::recursive_directory_iterator it(dir, ec), end; !ec && it != end;
           it.increment(ec)) {
        if (!it->is_regular_file(ec)) {
          continue;
        }
        const std::filesystem::path p = it->path();
        if (p.extension() != ext) {
          continue;
        }
        const auto t = std::filesystem::last_write_time(p, ec);
        if (best.empty() || t > best_time) {
          best = p;
          best_time = t;
        }
      }
      return best;
    };
    const std::filesystem::path build_dir = impl_->root / "build";
    if (impl_->proj.elf.empty()) {
      const auto elf = newest_with_ext(build_dir, ".elf");
      if (!elf.empty()) {
        impl_->proj.elf = elf;
      }
    }
    if (impl_->proj.hex.empty()) {
      const auto hex = newest_with_ext(build_dir, ".hex");
      if (!hex.empty()) {
        impl_->proj.hex = hex;
      }
    }
  }

  sync_ui_from_project();

  {
    std::string err;
    const auto cache = JLinkDeviceDatabase::default_cache_path(impl_->root);
    if (impl_->devices.load_cache(cache, err)) {
      impl_->devices.set_filter("");
    }
  }

  IMGUI_CHECKVERSION();
  ImGui::CreateContext();
  ImPlot::CreateContext();
  {
    ImPlotInputMap& map = ImPlot::GetInputMap();
    map.Pan = ImGuiMouseButton_Middle;
    map.Fit = ImGuiMouseButton_Left;
    map.ZoomRate = 0.15f;
  }
  ImGuiIO& io = ImGui::GetIO();
  io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_DockingEnable;
  io.ConfigDockingWithShift = false;

  {
    // 停靠布局 ini 统一放"可写配置目录"：仓库可写就用 <repo>/tool，否则退到
    // %APPDATA%\SimpleDebug（Windows）。旧代码从桌面快捷方式启动时会把 ini 写到
    // 当前工作目录，甚至 C:\Windows 下。
    std::error_code ini_ec;
    const std::filesystem::path cfg = config_dir(impl_->root);
    // 布局版本：本轮重排了面板尺寸（底部一行更高、连接面板更宽），老 ini 会让
    // 用户看到旧的比例，所以换名从默认布局起步；用户再拖一次就存到新文件里。
    ini_path_ = (cfg / "simple_debug_v3.ini").string();
    if (!std::filesystem::exists(ini_path_, ini_ec)) {
      const auto legacy_tool = impl_->root / "tool/motor_debug.ini";
      const auto legacy_root = impl_->root / "motor_debug.ini";
      if (std::filesystem::exists(legacy_tool, ini_ec)) {
        ini_path_ = legacy_tool.string();
      } else if (std::filesystem::exists(legacy_root, ini_ec)) {
        ini_path_ = legacy_root.string();
      }
    }
  }
  io.IniFilename = ini_path_.c_str();

  window_ = window;
  glfwSetWindowUserPointer(window, this);
#if GLFW_VERSION_MAJOR > 3 || (GLFW_VERSION_MAJOR == 3 && GLFW_VERSION_MINOR >= 3)
  glfwSetWindowContentScaleCallback(window, glfw_content_scale_callback);
#endif
  // 初始化时必须无条件建一次字体：apply_ui_scale() 在"缩放没变"时会提前返回，
  // 100% 缩放的机器上会一个字体都不加载，中文全部变成 "?"（真实踩过的坑）。
  ui_scale_ = window_content_scale(window);
  load_ui_prefs();  // 主题/语言要早于第一次 apply_theme，避免启动瞬间闪一下
  apply_theme();
  load_ui_fonts(ui_scale_);

  ImGui_ImplGlfw_InitForOpenGL(window, true);
  ImGui_ImplOpenGL3_Init("#version 150");
  renderer_inited_ = true;

  status_ = tr("state_disconnected");
  return true;
}

void App::shutdown() {
  if (!impl_) {
    return;
  }
  save_ui_prefs();
  impl_->stop_monitor();
  // 后台任务（连接 / 器件导入）同样要在 delete impl_ 之前收掉。
  impl_->wait_worker();
  // 烧写线程是 detached 的：不 join 就 delete impl_ 会 use-after-free，还会留下
  // 一个孤儿 JLink 进程。
  impl_->flash.stop_and_join();
  {
    std::string err;
    impl_->jlink.rtt_stop(err);
  }
  impl_->jlink.close();

  ImPlot::DestroyContext();
  ImGui_ImplOpenGL3_Shutdown();
  ImGui_ImplGlfw_Shutdown();
  ImGui::DestroyContext();
  delete impl_;
  impl_ = nullptr;
  window_ = nullptr;
  renderer_inited_ = false;
}

void App::apply_ui_scale(float ui_scale) {
  if (std::fabs(ui_scale - ui_scale_) < 0.01f) {
    return;
  }
  ui_scale_ = ui_scale;
  apply_theme();  // 内部会基于基准样式重新 ScaleAllSizes，这里不能重复缩放
  load_ui_fonts(ui_scale);
  if (renderer_inited_) {
    ImGui_ImplOpenGL3_DestroyFontsTexture();
  }
}

void App::load_ui_prefs() {
  // 主题与语言按用户习惯持久化；停靠布局走 ImGui 自己的 ini，这里只存这两项。
  if (!impl_) {
    return;
  }
  std::ifstream in(config_dir(impl_->root) / "ui.cfg");
  if (!in) {
    return;
  }
  std::string line;
  while (std::getline(in, line)) {
    if (line.rfind("theme=", 0) == 0) {
      theme_idx_ = line.substr(6) == "light" ? 1 : 0;
    } else if (line.rfind("lang=", 0) == 0) {
      lang_idx_ = line.substr(5) == "en" ? 1 : 0;
      set_lang(lang_idx_ == 1 ? Lang::En : Lang::Zh);
    }
  }
}

void App::save_ui_prefs() {
  if (!impl_) {
    return;
  }
  const std::filesystem::path path = config_dir(impl_->root) / "ui.cfg";
  std::error_code ec;
  std::filesystem::create_directories(path.parent_path(), ec);
  std::ofstream out(path, std::ios::trunc);
  if (!out) {
    return;
  }
  out << "theme=" << (theme_idx_ == 1 ? "light" : "dark") << '\n';
  out << "lang=" << (lang_idx_ == 1 ? "en" : "zh") << '\n';
}

// 连接超时被放弃之后，卡在 JLINKARM_* 里的线程可能迟到地成功。
// 此时驱动已经打开、状态机还停在"连接超时"，界面自相矛盾 —— 这里把它补回来。
void App::recover_abandoned_connect() {
  if (!connect_abandoned_ || connecting_) {
    return;
  }
  if (state_ != State::Disconnected || !impl_->jlink.is_open()) {
    return;
  }
  connect_abandoned_ = false;
  state_ = State::Connected;
  status_ = tr("connect_late_ok");
  log_event(status_);
  scan_rtt_channels();
}

void App::poll_backend() {
  if (!impl_) {
    return;
  }

  poll_worker();
  recover_abandoned_connect();

  if (window_ != nullptr) {
    const float ui_scale = window_content_scale(window_);
    if (std::fabs(ui_scale - ui_scale_) > 0.02f) {
      apply_ui_scale(ui_scale);
    }
  }

  std::vector<std::string> lines;
  impl_->flash.poll_logs(lines);
  for (auto& l : lines) {
    flash_log_.push_back(std::move(l));
  }

  bool ok = false;
  std::string msg;
  if (impl_->flash.take_finished(ok, msg)) {
    log_event(msg);
    status_ = msg;
    if (state_ == State::Flashing) {
      state_ = State::Disconnected;
      target_id_valid_ = false;
      if (ok) {
        log_event(tr("flash_reconnect_hint"));
        // JLink.exe 把探针抢走之后，我们持有的会话已经失效。之前只给一句提示，
        // 用户还得自己再点一次连接；这里直接重新连上（烧完就能接着看 RTT/波形）。
        impl_->jlink.close();
        begin_connect();
      }
    }
  }

  if (!rtt_paused_) {
    std::lock_guard<std::mutex> lock(impl_->rtt_mu);
    // 只有一个通道在收时不加前缀（大多数固件就一个 SEGGER_RTT_printf 通道），
    // 多通道时才用 [chN] 区分，避免把文本搅乱。
    int active = 0;
    for (int ch = 0; ch < 8; ++ch) {
      if (!impl_->rtt_accum_ch[static_cast<std::size_t>(ch)].empty()) ++active;
    }
    const int mask = impl_->rtt_chan_mask.load(std::memory_order_relaxed);
    int enabled = 0;
    for (int ch = 0; ch < 8; ++ch) {
      if (mask & (1 << ch)) ++enabled;
    }
    const bool need_prefix = enabled > 1;
    for (int ch = 0; ch < 8; ++ch) {
      std::string& src = impl_->rtt_accum_ch[static_cast<std::size_t>(ch)];
      if (src.empty()) continue;
      std::string chunk;
      if (need_prefix) {
        chunk = "[ch" + std::to_string(ch) + "] ";
      }
      chunk += src;
      append_rtt_chunk(rtt_text_, chunk, rtt_timestamp_, rtt_hex_);
      src.clear();
      ++rtt_revision_;
    }
    if (rtt_text_.size() > 256 * 1024) {
      rtt_text_.erase(0, rtt_text_.size() - 128 * 1024);
    }
  }
}

void App::set_root_hint(const std::filesystem::path& root) {
  g_root_hint = root;
}

std::string App::panel_window_name(const char* title_key, const char* dock_id) const {
  // 用 "###" 而不是 "##"：ImGui 的窗口 ID 会把 ## 之前的可见文案算进哈希，
  // 那样切换中英文后四个面板都变成新窗口，停靠布局全丢。
  return std::string(tr(title_key)) + "###" + dock_id;
}

bool App::begin_panel(const char* title_key, const char* dock_id, bool* open) {
  const std::string name = panel_window_name(title_key, dock_id);

  // 把标签拖出去时，ImGui 按鼠标落点 + 上次尺寸摆放浮动窗口，很容易有一半落到
  // 屏幕外（尤其从下排面板往上拖），标题栏都抓不住就等于把面板弄丢了。这里每帧
  // 把浮动窗口夹回工作区，并给一个下限尺寸。
  if (ImGuiWindow* w = ImGui::FindWindowByName(name.c_str())) {
    if (w->DockId == 0) {
      const ImGuiViewport* vp = ImGui::GetMainViewport();
      const ImVec2 wa = vp->WorkPos;
      const ImVec2 ws = vp->WorkSize;
      constexpr float kMinW = 340.0f;
      constexpr float kMinH = 240.0f;
      ImVec2 size = w->Size;
      ImVec2 pos = w->Pos;
      bool moved = false;
      if (size.x < kMinW) { size.x = (kMinW < ws.x) ? kMinW : ws.x; moved = true; }
      if (size.y < kMinH) { size.y = (kMinH < ws.y) ? kMinH : ws.y; moved = true; }
      if (size.x > ws.x) { size.x = ws.x; moved = true; }
      if (size.y > ws.y) { size.y = ws.y; moved = true; }
      if (pos.x + size.x > wa.x + ws.x) { pos.x = wa.x + ws.x - size.x; moved = true; }
      if (pos.y + size.y > wa.y + ws.y) { pos.y = wa.y + ws.y - size.y; moved = true; }
      if (pos.x < wa.x) { pos.x = wa.x; moved = true; }
      if (pos.y < wa.y) { pos.y = wa.y; moved = true; }
      if (moved) {
        ImGui::SetWindowPos(name.c_str(), pos, ImGuiCond_Always);
        ImGui::SetWindowSize(name.c_str(), size, ImGuiCond_Always);
      }
    }
  }

  // 返回值只表示"内容是否可见"；End() 由调用方无条件补上（见 draw_dock_panels）。
  return ImGui::Begin(name.c_str(), open);
}

void App::focus_panel(const char* title_key, const char* dock_id) {
  ImGui::SetWindowFocus(panel_window_name(title_key, dock_id).c_str());
}

void App::log_event(const std::string& msg) {
  const auto now = std::chrono::system_clock::now();
  const std::time_t t = std::chrono::system_clock::to_time_t(now);
  char ts[32]{};
  std::strftime(ts, sizeof(ts), "%H:%M:%S", std::localtime(&t));
  flash_log_.push_back(std::string("[") + ts + "] " + msg);
  if (flash_log_.size() > 2000) {
    flash_log_.erase(flash_log_.begin(), flash_log_.begin() + 500);
  }
}

std::string App::operation_log_text() const {
  std::string out;
  out.reserve(flash_log_.size() * 64);
  for (const auto& line : flash_log_) {
    out += line;
    out += '\n';
  }
  return out;
}

void App::copy_operation_log() {
  const std::string text = operation_log_text();
  if (text.empty()) {
    log_event(tr("log_empty"));
    return;
  }
  ImGui::SetClipboardText(text.c_str());
  log_event(tr("log_copied"));
}

void App::export_operation_log() {
  const std::string text = operation_log_text();
  if (text.empty()) {
    log_event(tr("log_empty"));
    return;
  }
  const auto now = std::chrono::system_clock::now();
  const std::time_t t = std::chrono::system_clock::to_time_t(now);
  char stamp[32]{};
  std::strftime(stamp, sizeof(stamp), "%Y%m%d_%H%M%S", std::localtime(&t));
  const auto path = impl_->root / ("simple_debug_log_" + std::string(stamp) + ".txt");
  std::ofstream out(path);
  if (!out) {
    log_event(tr("log_export_fail"));
    return;
  }
  out << text;
  log_event(std::string(tr("log_exported")) + ": " + path.string());
}

void App::clear_operation_log() {
  flash_log_.clear();
  log_event(tr("log_cleared"));
}

void App::log_scope_sample_snapshot() {
  if (state_ != State::Monitoring || impl_->hss.frames_ok() == 0) {
    return;
  }
  std::ostringstream oss;
  oss << tr("scope_sample");
  // 只在循环外取一次快照：last_values() 现在加锁并返回值拷贝，避免每通道取一次。
  const std::vector<float> vals = impl_->hss.last_values();
  std::size_t vi = 0;
  for (const auto& ch : impl_->scope_channels) {
    if (!ch.enabled) {
      continue;
    }
    if (vi >= vals.size()) {
      break;
    }
    if (vi > 0) {
      oss << " | ";
    }
    oss << ch.name << '=' << std::setprecision(9) << vals[vi];
    ++vi;
  }
  oss << " (ok=" << impl_->hss.frames_ok() << " drop=" << impl_->hss.frames_drop()
      << " ring=" << impl_->ring.count() << ')';
  log_event(oss.str());
  if (impl_->hss.values_look_stale()) {
    log_event(tr("scope_stale_warn"));
  }
}

void App::start_worker(const std::string& kind, std::function<bool(std::string&)> fn,
                       int timeout_ms) {
  impl_->start_worker(kind, std::move(fn), timeout_ms);
}

void App::begin_connect() {
  if (impl_->worker_busy()) {
    log_event(tr("busy_wait"));
    return;
  }
  sync_project_from_ui();
  target_id_valid_ = false;
  connecting_ = true;
  connect_abandoned_ = false;
  status_ = tr("state_connecting");
  log_event(tr("connect"));
  log_event(tr("state_connecting"));

  const std::string device = device_;
  const int speed = speed_khz_;
  start_worker("connect", [this, device, speed](std::string& msg) {
    if (!impl_->jlink.load(msg)) {
      return false;
    }
    if (!impl_->jlink.open(msg)) {
      return false;
    }
    if (!impl_->jlink.connect_swd(device.c_str(), speed, msg)) {
      impl_->jlink.close();
      return false;
    }
    std::uint32_t id = 0;
    std::string id_err;
    // DBGMCU 基址按系列不同：F0/F1/F2/F4/L4 在 0xE0042000，
    // H7 在 APB3 上的 0x5C004000（读 0xE0042000 只会拿到 0）。
    if (impl_->jlink.read_u32(0xE0042000u, id, id_err) && id != 0u && id != 0xFFFFFFFFu) {
      target_id_ = id;
      target_id_valid_ = true;
    } else if (impl_->jlink.read_u32(0x5C004000u, id, id_err) && id != 0u &&
               id != 0xFFFFFFFFu) {
      target_id_ = id;
      target_id_valid_ = true;
    }
    std::string ignore;
    impl_->jlink.reset_and_go(ignore);
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    impl_->jlink.rtt_start(ignore);
    return true;
  }, 8000);
}

void App::import_device_list() {
  if (impl_->worker_busy()) {
    log_event(tr("busy_wait"));
    return;
  }
  importing_devices_ = true;
  log_event(tr("device_list_importing"));
  const auto cache = JLinkDeviceDatabase::default_cache_path(impl_->root);
  start_worker("devices", [this, cache](std::string& msg) {
    return impl_->devices.export_from_jlink(cache, msg);
  }, 30000);
}

void App::poll_worker() {
  if (impl_->check_worker_timeout()) {
    const bool was_connecting = connecting_;
    connecting_ = false;
    importing_devices_ = false;
    if (was_connecting) {
      connect_abandoned_ = true;
      state_ = State::Disconnected;
      status_ = tr("connect_timeout");
      log_event(status_);
    } else {
      log_event(tr("worker_timeout"));
    }
    return;
  }
  std::string kind;
  bool ok = false;
  std::string msg;
  if (!impl_->take_worker_result(kind, ok, msg)) {
    return;
  }
  if (kind == "connect") {
    connecting_ = false;
    if (ok) {
      state_ = State::Connected;
      status_ = tr("state_connected");
      log_event(status_);
      // 连上就顺便把固件里开了哪几个 RTT 通道捞出来（RAM 里找 "SEGGER RTT"），
      // 用户不用再去猜通道号。
      scan_rtt_channels();
    } else {
      state_ = State::Disconnected;
      status_ = msg.empty() ? tr("state_disconnected") : msg;
      log_event(status_);
    }
    return;
  }
  if (kind == "devices") {
    importing_devices_ = false;
    if (ok) {
      impl_->devices.set_filter(device_filter_);
      log_event(std::string(tr("device_list_ok")) + " (" +
                std::to_string(impl_->devices.size()) + ")");
    } else {
      log_event(msg.empty() ? tr("device_list_fail") : msg);
    }
  }
}

void App::scan_rtt_channels() {
  std::string err;
  std::vector<md::RttChannel> chans;
  if (impl_->jlink.rtt_scan_channels(chans, err)) {
    rtt_channels_ = chans;
    rtt_chan_on_.fill(false);
    int mask = 0;
    for (std::size_t i = 0; i < rtt_channels_.size() && i < rtt_chan_on_.size(); ++i) {
      rtt_chan_on_[i] = true;
      if (rtt_channels_[i].index >= 0 && rtt_channels_[i].index < 8) {
        mask |= (1 << rtt_channels_[i].index);
      }
    }
    impl_->rtt_chan_mask.store(mask);
    char buf[128];
    std::snprintf(buf, sizeof(buf), tr("rtt_channels_found"),
                  static_cast<int>(rtt_channels_.size()));
    log_event(buf);
    // 诊断：START 的返回码 < 0 说明终端没能绑到控制块上，界面上会一直是空的。
    {
      char diag[96];
      std::snprintf(diag, sizeof(diag), "%s %d", tr("rtt_bind_rc"),
                    impl_->jlink.rtt_start_rc());
      log_event(diag);
    }
  } else {
    rtt_channels_.clear();
    rtt_chan_on_.fill(false);
    rtt_chan_on_[0] = true;
    impl_->rtt_chan_mask.store(1);
    log_event(std::string(tr("rtt_channels_scan_failed")) + " " + err);
  }
  rtt_chan_ready_ = true;
}

void App::sync_ui_from_project() {
  const Project& p = impl_->proj;
  snprintf(device_, sizeof(device_), "%s", p.device.c_str());
  speed_khz_ = p.speed_khz;
  snprintf(hex_path_, sizeof(hex_path_), "%s", p.hex.string().c_str());
  snprintf(elf_path_, sizeof(elf_path_), "%s", p.elf.string().c_str());
  snprintf(script_path_, sizeof(script_path_), "%s", p.script.string().c_str());
  flash_erase_ = p.flash_erase;
  flash_verify_ = p.flash_verify;
  flash_run_ = p.flash_run;
}

void App::sync_project_from_ui() {
  Project& p = impl_->proj;
  p.device = device_;
  p.speed_khz = speed_khz_;
  p.hex = hex_path_;
  p.elf = elf_path_;
  p.script = script_path_;
  p.flash_erase = flash_erase_;
  p.flash_verify = flash_verify_;
  p.flash_run = flash_run_;
}

bool App::load_project_file(const std::filesystem::path& path) {
  std::string err;
  if (!load_project(path, impl_->proj, err)) {
    status_ = err;
    log_event(err);
    return false;
  }
  impl_->project_path = path;
  sync_ui_from_project();
  log_event(std::string(tr("project_load")) + ": " + path.string());
  return true;
}

bool App::save_project_file(const std::filesystem::path& path) {
  sync_project_from_ui();
  std::filesystem::path out = path;
  if (out.extension() == ".motorproj") {
    out = out.parent_path() / kDefaultProjectFile;
  }
  std::string err;
  if (!save_project(out, impl_->proj, err)) {
    status_ = err;
    log_event(err);
    return false;
  }
  impl_->project_path = out;
  log_event(std::string(tr("project_save")) + ": " + out.string());
  return true;
}

void App::start_flash_job() {
  sync_project_from_ui();
  std::string err;
  if (!write_flash_script(impl_->proj, impl_->root, impl_->generated_script, err)) {
    // 脚本没写成就意味着烧录根本没开始：必须把状态退回空闲，否则界面会永远卡在“烧录中”。
    state_ = State::Disconnected;
    target_id_valid_ = false;
    status_ = err;
    log_event(err);
    return;
  }
  log_event(std::string(tr("flash_btn")) + " -> " + impl_->generated_script.filename().string());
  impl_->flash.start(impl_->generated_script, impl_->root);
}

std::string App::filtered_rtt_text() const {
  if (rtt_filter_[0] == '\0') {
    return rtt_text_;
  }
  std::string out;
  out.reserve(rtt_text_.size());
  std::istringstream iss(rtt_text_);
  std::string line;
  const std::string needle(rtt_filter_);
  while (std::getline(iss, line)) {
    if (line.find(needle) != std::string::npos) {
      out += line;
      out += '\n';
    }
  }
  return out;
}

void App::export_rtt_log() {
  if (rtt_text_.empty()) {
    log_event(tr("log_empty"));
    return;
  }
  std::filesystem::path target;
  if (!save_text_file_dialog(target, "simple_debug_rtt.log", impl_->root, tr("rtt_save"),
                             "*.log", "log", tr("file_filter_log"))) {
    log_event(tr("save_cancelled"));
    return;
  }
  std::ofstream out(target);
  if (!out) {
    log_event(tr("log_export_fail"));
    return;
  }
  out << rtt_text_;
  log_event(std::string(tr("rtt_save")) + ": " + display_path(target));
}

void App::sync_scope_channels_to_reader() {
  impl_->hss.set_channels(impl_->scope_channels);
  std::size_t n = 0;
  for (const auto& ch : impl_->scope_channels) {
    if (ch.enabled) {
      ++n;
    }
  }
  impl_->ring.set_channel_count(std::min(n, kMaxScopeChannels));
}

void App::load_scope_symbols_from_elf() {
  std::string err;
  const auto elf = impl_->elf_path();
  if (elf.empty()) {
    log_event(tr("scope_need_elf"));
    return;
  }
  if (!load_elf_scope_symbols(elf, impl_->scope_symbols, err)) {
    // 报错已经带了路径与原因，这里不再追加；重复调用由调用方控制频率。
    log_event(err);
    return;
  }
  impl_->scope_var_tree_dirty = true;
  log_event(std::string(tr("scope_symbols_ok")) + " (" +
              std::to_string(impl_->scope_symbols.size()) + ")");
}

void App::reset_scope_plot_view() {
  scope_plot_limits_valid_ = false;
  scope_limits_applied_ = false;
  if (scope_auto_follow_) {
    scope_follow_x_ = true;
    scope_follow_y_ = true;
    scope_follow_x_span_ = kScopeFollowXSpanDefault;
    scope_follow_y_scale_ = 1.0f;
  }
}

void App::auto_fit_scope_plot() {
  float ymin = 0.0f;
  float ymax = 0.0f;
  bool any = false;
  for (const auto& series : plot_ch_) {
    for (float v : series) {
      if (!std::isfinite(v)) {
        continue;
      }
      if (!any) {
        ymin = ymax = v;
        any = true;
      } else {
        ymin = std::min(ymin, v);
        ymax = std::max(ymax, v);
      }
    }
  }
  if (!any) {
    ymin = -1.0f;
    ymax = 1.0f;
  } else {
    const float span = ymax - ymin;
    const float pad =
        (span > 1e-6f) ? span * 0.08f + 0.01f : std::max(std::abs(ymax) * 0.02f, 0.05f);
    ymin -= pad;
    ymax += pad;
  }
  scope_y_min_ = ymin;
  scope_y_max_ = ymax;
  scope_x_min_ = 0.0;
  scope_x_max_ = plot_x_.empty() ? 1000.0 : static_cast<double>(plot_x_.size());
  scope_plot_limits_valid_ = true;
}

void App::update_scope_follow_limits(bool update_x, bool update_y) {
  const std::size_t n = plot_x_.empty() ? 0 : plot_x_.size();
  if (n == 0) {
    if (update_x) {
      scope_x_min_ = 0.0;
      scope_x_max_ = 1.0;
    }
    if (update_y) {
      scope_y_min_ = -1.0;
      scope_y_max_ = 1.0;
    }
    return;
  }

  const float x_span_cap = static_cast<float>(std::max<std::size_t>(n, 1));
  const std::size_t x_span = static_cast<std::size_t>(
      std::clamp(scope_follow_x_span_, kScopeFollowXSpanMin, x_span_cap));
  scope_follow_x_span_ = static_cast<float>(x_span);
  const std::size_t i0 = (n > x_span) ? n - x_span : 0;

  if (update_x) {
    scope_x_min_ = static_cast<double>(i0);
    scope_x_max_ = static_cast<double>(n);
  }

  if (update_y) {
    float ymin = 0.0f;
    float ymax = 0.0f;
    bool any = false;
    for (const auto& series : plot_ch_) {
      for (std::size_t i = i0; i < n && i < series.size(); ++i) {
        const float v = series[i];
        if (!std::isfinite(v)) {
          continue;
        }
        if (!any) {
          ymin = ymax = v;
          any = true;
        } else {
          ymin = std::min(ymin, v);
          ymax = std::max(ymax, v);
        }
      }
    }
    if (!any) {
      scope_y_min_ = -1.0;
      scope_y_max_ = 1.0;
    } else {
      const float span = ymax - ymin;
      const float pad =
          (span > 1e-6f) ? span * 0.08f + 0.01f : std::max(std::abs(ymax) * 0.02f, 0.05f);
      const float y_scale = std::clamp(scope_follow_y_scale_, 0.05f, 20.0f);
      const float mid = (ymin + ymax) * 0.5f;
      const float half = (span * 0.5f + pad) * y_scale;
      scope_y_min_ = static_cast<double>(mid - half);
      scope_y_max_ = static_cast<double>(mid + half);
    }
  }
  scope_plot_limits_valid_ = true;
}

void App::draw_scope_plot_context_menu() {
  ImGui::SetNextWindowSizeConstraints(ImVec2(220.0f, 0.0f), ImVec2(FLT_MAX, FLT_MAX));
  if (!ImGui::BeginPopup("scope_plot_ctx")) {
    return;
  }

  if (ImGui::MenuItem(tr("scope_auto_follow"), nullptr, scope_auto_follow_)) {
    if (scope_auto_follow_) {
      scope_follow_x_ = true;
      scope_follow_y_ = true;
      scope_follow_x_span_ = kScopeFollowXSpanDefault;
      scope_follow_y_scale_ = 1.0f;
      scope_limits_applied_ = false;
    }
  }
  ImGui::MenuItem(tr("freeze"), nullptr, &freeze_scope_);

  if (ImGui::MenuItem(tr("scope_reset_view"), nullptr, false, false)) {
    scope_auto_follow_ = true;
    reset_scope_plot_view();
  }
  if (ImGui::MenuItem(tr("scope_ctx_fit_all"), nullptr, false, false)) {
    scope_auto_follow_ = false;
    auto_fit_scope_plot();
    scope_limits_applied_ = false;
  }
  ImGui::MenuItem(tr("scope_ctx_crosshair"), nullptr, &scope_plot_crosshair_);

  ImGui::Separator();
  if (ImGui::MenuItem(tr("scope_ctx_pick_vars"))) {
    open_scope_var_picker_ = true;
  }
  if (ImGui::MenuItem(tr("scope_ctx_reload_elf"))) {
    scope_symbols_tried_ = false;
    load_scope_symbols_from_elf();
  }
  if (ImGui::MenuItem(tr("export_csv"), nullptr, false, false)) {
    export_scope_csv();
  }

  const std::size_t n = plot_x_.empty() ? 0 : plot_x_.size();
  const float x_span_max = static_cast<float>(std::max<std::size_t>(n, 1));

  ImGui::Separator();
  if (ImGui::BeginMenu(tr("scope_ctx_x_axis"))) {
    ImGui::SetNextItemWidth(140.0f);
    if (ImGui::DragFloat(tr("scope_ctx_visible_points"), &scope_follow_x_span_, 1.0f,
                         kScopeFollowXSpanMin, x_span_max, "%.0f")) {
      scope_follow_x_span_ =
          std::clamp(scope_follow_x_span_, kScopeFollowXSpanMin, x_span_max);
      if (scope_auto_follow_) {
        scope_follow_x_ = true;
        scope_limits_applied_ = false;
      }
    }
    if (ImGui::MenuItem(tr("scope_ctx_span_default"), nullptr, false, false)) {
      scope_follow_x_span_ = kScopeFollowXSpanDefault;
      scope_follow_x_ = true;
      scope_limits_applied_ = false;
    }
    if (ImGui::MenuItem(tr("scope_ctx_resume_x_follow"), nullptr, false, !scope_follow_x_)) {
      scope_follow_x_ = true;
      scope_limits_applied_ = false;
    }
    ImGui::EndMenu();
  }

  if (ImGui::BeginMenu(tr("scope_ctx_y_axis"))) {
    ImGui::SetNextItemWidth(140.0f);
    if (ImGui::DragFloat(tr("scope_ctx_y_scale"), &scope_follow_y_scale_, 0.02f, 0.05f, 20.0f,
                         "%.2f")) {
      scope_follow_y_scale_ = std::clamp(scope_follow_y_scale_, 0.05f, 20.0f);
      if (scope_auto_follow_) {
        scope_follow_y_ = true;
        scope_limits_applied_ = false;
      }
    }
    if (ImGui::MenuItem(tr("scope_ctx_y_scale_reset"), nullptr, false, false)) {
      scope_follow_y_scale_ = 1.0f;
      scope_follow_y_ = true;
      scope_limits_applied_ = false;
    }
    if (ImGui::MenuItem(tr("scope_ctx_resume_y_follow"), nullptr, false, !scope_follow_y_)) {
      scope_follow_y_ = true;
      scope_limits_applied_ = false;
    }
    ImGui::EndMenu();
  }

  ImGui::EndPopup();
}

void App::scope_plot_handle_user_input() {
  if (!ImPlot::IsPlotHovered() && !ImPlot::IsAxisHovered(ImAxis_X1) &&
      !ImPlot::IsAxisHovered(ImAxis_Y1)) {
    return;
  }

  const ImGuiIO& io = ImGui::GetIO();
  const ImPlotInputMap& map = ImPlot::GetInputMap();
  bool stop_follow_x = false;
  bool stop_follow_y = false;

  if (ImPlot::IsAxisHovered(ImAxis_X1) && io.MouseDown[0] &&
      (std::abs(io.MouseDelta.x) > 0.5f || std::abs(io.MouseDelta.y) > 0.5f)) {
    stop_follow_x = true;
  }
  if (ImPlot::IsAxisHovered(ImAxis_Y1) && io.MouseDown[0] &&
      (std::abs(io.MouseDelta.x) > 0.5f || std::abs(io.MouseDelta.y) > 0.5f)) {
    stop_follow_y = true;
  }

  if (ImPlot::IsPlotHovered()) {
    if (io.MouseDown[map.Pan] &&
        (std::abs(io.MouseDelta.x) > 0.5f || std::abs(io.MouseDelta.y) > 0.5f)) {
      stop_follow_x = true;
      stop_follow_y = true;
    }
    if (io.MouseDoubleClicked[map.Fit]) {
      stop_follow_x = true;
      stop_follow_y = true;
    }
  }

  if (!stop_follow_x && !stop_follow_y) {
    return;
  }

  if (stop_follow_x) {
    scope_follow_x_ = false;
  }
  if (stop_follow_y) {
    scope_follow_y_ = false;
  }

  const ImPlotRect lim = ImPlot::GetPlotLimits();
  scope_x_min_ = lim.X.Min;
  scope_x_max_ = lim.X.Max;
  scope_y_min_ = lim.Y.Min;
  scope_y_max_ = lim.Y.Max;
  scope_plot_limits_valid_ = true;
  scope_limits_applied_ = false;
}

void App::export_scope_csv() {
  if (plot_x_.empty() || plot_ch_.empty()) {
    log_event(tr("csv_no_data"));
    return;
  }
  std::filesystem::path path;
  if (!save_text_file_dialog(path, "simple_debug_scope.csv", impl_->root, tr("export_csv"),
                             "*.csv", "csv", tr("file_filter_csv"))) {
    log_event(tr("save_cancelled"));
    return;
  }
  std::ofstream out(path);
  if (!out) {
    log_event(std::string(tr("export_csv")) + " 失败: " + display_path(path));
    return;
  }
  out << "sample";
  for (const auto& name : plot_trace_names_) {
    out << "," << name;
  }
  out << "\n";
  const std::size_t n = plot_x_.size();
  for (std::size_t i = 0; i < n; ++i) {
    out << i;
    for (std::size_t c = 0; c < plot_ch_.size(); ++c) {
      if (i < plot_ch_[c].size()) {
        out << "," << plot_ch_[c][i];
      } else {
        out << ",";
      }
    }
    out << "\n";
  }
  log_event(std::string(tr("export_csv")) + ": " + display_path(path));
}

void App::reset_dock_layout() {
  // 重建停靠布局：先把所有面板重新显示，否则之前被"视图"隐藏的面板即使在新建的
  // dock 节点里也仍然是隐藏状态，看起来像重置没生效。
  show_connection_ = true;
  show_flash_ = true;
  show_rtt_ = true;
  show_scope_ = true;
  if (std::filesystem::exists(ini_path_)) {
    std::error_code ec;
    std::filesystem::remove(ini_path_, ec);
  }
  dock_layout_built_ = false;
  ImGui::DockBuilderRemoveNode(ImGui::GetID("MainDockSpace"));
  log_event(tr("reset_layout"));
}

void App::draw_empty_dock_hints(ImGuiID dockspace_id) {
  ImGuiDockNode* root = ImGui::DockBuilderGetNode(dockspace_id);
  if (root == nullptr) {
    return;
  }
  // ImGui 不会回收"被拖空的中心节点"：把该节点里唯一的面板拖出去后，那块区域就
  // 一直空着（实测占到整个窗口的 60%），用户会以为界面坏了。这里给每个空的叶子
  // 节点挂一个提示窗口：既解释了这块空白，也提供一键恢复默认布局。
  ImGuiDockNode* stack[16]{};
  int top = 0;
  stack[top++] = root;
  while (top > 0) {
    ImGuiDockNode* node = stack[--top];
    for (int i = 0; i < 2; ++i) {
      if (node->ChildNodes[i] != nullptr && top < 16) {
        stack[top++] = node->ChildNodes[i];
      }
    }
    if (node->ChildNodes[0] != nullptr || node->ChildNodes[1] != nullptr) {
      continue;  // 还有子节点：交给子节点判断
    }
    if (node->Size.x < 220.0f || node->Size.y < 140.0f) {
      continue;  // 太小的空节点不值得占一个标签
    }
    bool has_real_window = false;
    for (int i = 0; i < node->Windows.Size; ++i) {
      const char* wname = node->Windows[i]->Name;
      if (wname != nullptr && std::strstr(wname, kDockHintMarker) == nullptr) {
        has_real_window = true;
        break;
      }
    }
    if (has_real_window) {
      continue;
    }

    char hint_name[128]{};
    std::snprintf(hint_name, sizeof(hint_name), "%s%s%08X", tr("dock_empty_title"),
                  kDockHintMarker, static_cast<unsigned>(node->ID));
    ImGui::SetNextWindowDockID(node->ID, ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(380.0f, 160.0f), ImGuiCond_FirstUseEver);
    if (ImGui::Begin(hint_name, nullptr,
                     ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoCollapse)) {
      space(4.0f);
      ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x);
      ImGui::TextDisabled("%s", tr("dock_empty_hint"));
      ImGui::PopTextWrapPos();
      space(8.0f);
      if (secondary_button(tr("dock_empty_reset"), ImVec2(0.0f, 0.0f), Icon::Refresh)) {
        ImGui::End();
        reset_dock_layout();
        return;
      }
    }
    ImGui::End();
  }
}

void App::setup_default_dock_layout(ImGuiID dockspace_id, const ImVec2& size) {
  if (dock_layout_built_) {
    return;
  }
  dock_layout_built_ = true;

  if (std::filesystem::exists(ini_path_)) {
    return;
  }

  ImGui::DockBuilderRemoveNode(dockspace_id);
  ImGui::DockBuilderAddNode(dockspace_id, ImGuiDockNodeFlags_DockSpace);
  ImGui::DockBuilderSetNodeSize(dockspace_id, size);

  // 比例会随 DPI 缩放算歪（2532px 的 dock 空间里 0.30 只落出 410px），所以拆完
  // 再显式给节点定尺寸：同一个 size 坐标系，结果可预期。
  const float left_w = size.x * 0.26f;
  const float bottom_h = size.y * 0.30f;

  ImGuiID dock_main = dockspace_id;
  ImGuiID dock_left =
      ImGui::DockBuilderSplitNode(dock_main, ImGuiDir_Left, 0.26f, nullptr, &dock_main);
  ImGui::DockBuilderSetNodeSize(dock_left, ImVec2(left_w, size.y));
  ImGuiID dock_bottom =
      ImGui::DockBuilderSplitNode(dock_main, ImGuiDir_Down, 0.30f, nullptr, &dock_main);
  ImGui::DockBuilderSetNodeSize(dock_bottom, ImVec2(size.x - left_w, bottom_h));
  ImGuiID dock_bottom_left =
      ImGui::DockBuilderSplitNode(dock_bottom, ImGuiDir_Left, 0.5f, nullptr, &dock_bottom);

  ImGui::DockBuilderDockWindow(panel_window_name("panel_connection", "panel_conn").c_str(),
                               dock_left);
  ImGui::DockBuilderDockWindow(panel_window_name("tab_flash", "panel_flash").c_str(),
                               dock_bottom_left);
  ImGui::DockBuilderDockWindow(panel_window_name("tab_rtt", "panel_rtt").c_str(), dock_bottom);
  // 终端默认和 RTT 叠成一个 tab：两者都是"看输出 + 敲东西"，放一起最省地方。
  ImGui::DockBuilderDockWindow(panel_window_name("tab_term", "panel_term").c_str(), dock_bottom);
  ImGui::DockBuilderDockWindow(panel_window_name("tab_scope", "panel_scope").c_str(), dock_main);
  ImGui::DockBuilderFinish(dockspace_id);
}

void App::draw_menu_bar() {
  if (ImGui::BeginMenuBar()) {
    if (ImGui::BeginMenu(tr("menu_view"))) {
      ImGui::MenuItem(tr("panel_connection"), nullptr, &show_connection_);
      ImGui::MenuItem(tr("tab_flash"), nullptr, &show_flash_);
      ImGui::MenuItem(tr("tab_rtt"), nullptr, &show_rtt_);
      ImGui::MenuItem(tr("tab_scope"), nullptr, &show_scope_);
      ImGui::MenuItem(tr("tab_term"), nullptr, &show_terminal_);
      ImGui::Separator();
      if (ImGui::MenuItem(tr("reset_layout"))) {
        reset_dock_layout();
      }
      ImGui::EndMenu();
    }
    if (ImGui::BeginMenu(tr("menu_project"))) {
      if (ImGui::MenuItem(tr("project_load"))) {
        load_project_file(impl_->project_path);
      }
      if (ImGui::MenuItem(tr("project_save"))) {
        save_project_file(impl_->project_path);
      }
      ImGui::EndMenu();
    }
    if (ImGui::BeginMenu(tr("menu_theme"))) {
      if (ImGui::MenuItem(tr("theme_dark"), nullptr, theme_idx_ == 0)) {
        theme_idx_ = 0;
        apply_theme();  // 缩放由 apply_theme 内部基于基准样式完成
        save_ui_prefs();
      }
      if (ImGui::MenuItem(tr("theme_light"), nullptr, theme_idx_ == 1)) {
        theme_idx_ = 1;
        apply_theme();
        save_ui_prefs();
      }
      ImGui::EndMenu();
    }
    if (ImGui::BeginMenu(tr("lang"))) {
      if (ImGui::MenuItem("中文", nullptr, lang_idx_ == 0)) {
        lang_idx_ = 0;
        set_lang(Lang::Zh);
        save_ui_prefs();
      }
      if (ImGui::MenuItem("English", nullptr, lang_idx_ == 1)) {
        lang_idx_ = 1;
        set_lang(Lang::En);
        save_ui_prefs();
      }
      ImGui::EndMenu();
    }
    // 右侧常驻状态：器件 + 会话状态，省得每次都去左边面板看。
    {
      const char* state_text = tr("state_disconnected");
      if (state_ == State::Flashing) {
        state_text = tr("state_flashing");
      } else if (state_ == State::Monitoring) {
        state_text = tr("state_monitoring");
      } else if (state_ == State::Connected) {
        state_text = tr("state_connected");
      }
      char buf[192];
      std::snprintf(buf, sizeof(buf), "%s   ·   %s", device_, state_text);
      const float text_w = ImGui::CalcTextSize(buf).x;
      const float win_w = ImGui::GetWindowWidth();
      if (win_w > text_w + 320.0f) {
        const float right_x = ImGui::GetWindowContentRegionMax().x - text_w - 18.0f;
        if (right_x > ImGui::GetCursorPosX()) {
          ImGui::SameLine(right_x);
        } else {
          ImGui::SameLine();
        }
        ImGui::PushStyleColor(ImGuiCol_Text, g_pal.text_muted);
        ImGui::TextUnformatted(buf);
        ImGui::PopStyleColor();
      }
    }
    ImGui::EndMenuBar();
  }
}

void App::draw_device_selector() {
  auto& db = impl_->devices;
  ImGui::TextUnformatted(tr("target_device"));
  if (db.empty()) {
    ImGui::TextDisabled("%s", tr("device_list_missing"));
    ImGui::BeginDisabled(importing_devices_);
    if (ImGui::Button(importing_devices_ ? tr("device_list_importing")
                                         : tr("device_list_import"))) {
      import_device_list();
    }
    ImGui::EndDisabled();
    ImGui::SetNextItemWidth(-1.0f);
    ImGui::InputText("##device_manual", device_, sizeof(device_));
    return;
  }

  // 搜索框放进下拉弹窗里：1.3 万条器件在一个独立输入框里过滤、列表却在另一个
  // 弹窗里，是旧版最别扭的地方。现在打开下拉就能边打字边看结果。
  const char* preview = device_[0] != '\0' ? device_ : tr("device_select_hint");
  ImGui::SetNextItemWidth(-1.0f);
  if (ImGui::BeginCombo("##device_combo", preview,
                        ImGuiComboFlags_HeightLarge | ImGuiComboFlags_PopupAlignLeft)) {
    if (ImGui::IsWindowAppearing()) {
      device_filter_[0] = '\0';
      db.set_filter("");
      ImGui::SetKeyboardFocusHere();
    }
    ImGui::SetNextItemWidth(-1.0f);
    if (ImGui::InputTextWithHint("##devfilter", tr("device_filter_hint"), device_filter_,
                                 sizeof(device_filter_))) {
      db.set_filter(device_filter_);
    }
    ImGui::Separator();

    const auto& idxs = db.filtered_indices();
    if (idxs.empty()) {
      ImGui::TextDisabled("%s", tr("device_filter_empty"));
    } else {
      constexpr int kShowMax = 2000;
      const int n = static_cast<int>(idxs.size() > kShowMax ? kShowMax : idxs.size());
      ImGuiListClipper clipper;
      clipper.Begin(n);
      while (clipper.Step()) {
        for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row) {
          const auto& e =
              db.entries()[static_cast<std::size_t>(idxs[static_cast<std::size_t>(row)])];
          const bool selected = (e.name == device_);
          char label[192];
          snprintf(label, sizeof(label), "%s — %s", e.vendor.c_str(), e.name.c_str());
          if (ImGui::Selectable(label, selected)) {
            snprintf(device_, sizeof(device_), "%s", e.name.c_str());
            ImGui::CloseCurrentPopup();
          }
          ImGui::SetItemTooltip("%s", label);
          if (selected) {
            ImGui::SetItemDefaultFocus();
          }
        }
      }
      if (static_cast<int>(idxs.size()) > kShowMax) {
        ImGui::TextDisabled("%s (%zu)", tr("device_filter_more"),
                            idxs.size() - static_cast<std::size_t>(kShowMax));
      }
    }
    ImGui::EndCombo();
  }

  ImGui::BeginDisabled(importing_devices_);
  if (ImGui::Button(importing_devices_ ? tr("device_list_importing")
                                       : tr("device_list_refresh"))) {
    import_device_list();
  }
  ImGui::EndDisabled();
}

void App::draw_connection_panel() {
  const bool session = impl_->jlink.is_open();
  const bool monitoring = state_ == State::Monitoring;
  const bool flashing = state_ == State::Flashing;
  const bool can_monitor = session;
  const ImGuiStyle& style = ImGui::GetStyle();
  const float gap = style.ItemSpacing.x;
  const float btn_h = 34.0f;
  const ImVec2 full(-1.0f, btn_h);
  const float half_w = (ImGui::GetContentRegionAvail().x - gap) * 0.5f;

  // 面板被压矮时（窗口拉小或停靠节点被挤），上半部分必须能滚动，
  // 否则「会话」卡片会被直接裁掉、又翻不到；底部日志保留固定最小高度。
  const float log_min = 110.0f;
  const float top_h =
      std::max(150.0f, ImGui::GetContentRegionAvail().y - log_min - gap * 2.0f);
  ImGui::BeginChild("conn_scroll", ImVec2(0.0f, top_h), ImGuiChildFlags_None,
                    ImGuiWindowFlags_NoBackground);

  // 顶部状态徽章：一眼看出当前处于哪种状态，不用去读下面的文字。
  {
    const char* label = tr("state_disconnected");
    ImVec4 color = g_pal.text_muted;
    if (connecting_) {
      label = tr("state_connecting");
      color = g_pal.accent;
    } else if (flashing) {
      label = tr("state_flashing");
      color = g_pal.warn;
    } else if (monitoring) {
      label = tr("state_monitoring");
      color = g_pal.success;
    } else if (session) {
      label = tr("state_connected");
      color = g_pal.accent;
    }
    status_pill(label, color);
  }
  space(12);

  // ---- 目标连接 ----
  begin_card("conn_target_card", 0.0f);
  section_header(tr("target_info"));
  draw_device_selector();
  labeled_input_int(tr("speed_khz"), "##conn_speed", &speed_khz_, 100, 1000,
                    tr("speed_hint"));
  if (speed_khz_ < 100) {
    speed_khz_ = 100;
  }
  space(6);
  // 连接放到后台线程：无探针时 SEGGER 会弹自己的探针选择框，旧版会把整个界面
  // 卡住十几秒到半分钟，用户以为程序死了。
  ImGui::BeginDisabled(connecting_ || session || impl_->worker_busy());
  if (primary_button(connecting_ ? tr("state_connecting") : tr("connect"), full, Icon::Plug)) {
    begin_connect();
  }
  ImGui::EndDisabled();
  end_card();
  space(10);

  // ---- 会话控制 ----
  begin_card("conn_actions_card", 0.0f);
  ImGui::BeginDisabled(!session);
  if (secondary_button(tr("disconnect"), ImVec2(half_w, btn_h), Icon::X)) {
    impl_->stop_monitor();
    {
      std::string err;
      impl_->jlink.rtt_stop(err);
    }
    impl_->jlink.close();
    state_ = State::Disconnected;
    target_id_valid_ = false;
    status_ = tr("state_disconnected");
    log_event(tr("state_disconnected"));
  }
  ImGui::EndDisabled();

  ImGui::BeginDisabled(!can_monitor);
  ImGui::SameLine(0.0f, gap);
  if (secondary_button(monitoring ? tr("monitor_stop") : tr("monitor_start"),
                       ImVec2(half_w, btn_h), monitoring ? Icon::Stop : Icon::Play)) {
    if (monitoring) {
      impl_->stop_monitor();
      state_ = State::Connected;
      status_ = tr("state_connected");
    } else {
      bool any = false;
      for (const auto& ch : impl_->scope_channels) {
        if (ch.enabled) {
          any = true;
          break;
        }
      }
      if (!any) {
        status_ = tr("scope_no_channels");
        log_event(tr("scope_no_channels"));
      } else {
        sync_scope_channels_to_reader();
        {
          std::string err;
          if (!impl_->jlink.ensure_running(err)) {
            log_event(err);
          }
          const ScopeChannelDef* probe_ch = nullptr;
          for (const auto& ch : impl_->scope_channels) {
            if (ch.enabled) {
              probe_ch = &ch;
              break;
            }
          }
          if (probe_ch != nullptr) {
            std::uint8_t raw[8]{};
            if (impl_->jlink.read_mem_bytes(probe_ch->address, raw,
                                            static_cast<int>(probe_ch->size), err)) {
              const float probe =
                  decode_scope_sample(raw, probe_ch->size, probe_ch->type);
              log_event(std::string(tr("scope_probe_once")) + " " + probe_ch->name +
                        " = " + std::to_string(probe));
            } else {
              log_event(std::string(tr("scope_probe_fail")) + " " + err);
              status_ = err;
            }
          }
        }
        impl_->stop_monitor();
        impl_->monitor_stop = false;
        impl_->monitor_thread = std::thread(&Impl::monitor_loop, impl_);
        state_ = State::Monitoring;
        status_ = tr("state_monitoring");
        last_scope_log_tp_ = std::chrono::steady_clock::now();
      }
    }
  }
  ImGui::EndDisabled();

  space(8);
  ImGui::BeginDisabled(flashing);
  if (secondary_button(tr("flash"), full, Icon::Bolt)) {
    show_flash_ = true;
    focus_panel("tab_flash", "panel_flash");
    impl_->stop_monitor();
    impl_->jlink.close();
    state_ = State::Flashing;
    status_ = tr("state_flashing");
    start_flash_job();
  }
  ImGui::EndDisabled();
  end_card();
  space(10);

  // ---- 会话信息 ----
  begin_card("conn_info_card", 0.0f);
  section_header(tr("target_session"));
  kv_row(tr("target_device"), device_);
  kv_row(tr("target_id"), target_id_valid_ ? format_hex32(target_id_) : tr("id_unknown"));
  kv_row("HEX", hex_path_);
  kv_row("ELF", elf_path_);
  space(6);
  // status_ 是缓存的字符串，切语言后不会自己更新；空闲态直接用当前语言的文案。
  const std::string session_text =
      (state_ == State::Disconnected && !impl_->jlink.is_open()) ? tr("state_disconnected")
                                                                : status_;
  ImGui::PushTextWrapPos(0.0f);
  ImGui::PushStyleColor(ImGuiCol_Text, g_pal.text_muted);
  ImGui::TextUnformatted(session_text.c_str());
  ImGui::PopStyleColor();
  ImGui::PopTextWrapPos();
  end_card();

  ImGui::EndChild();
  ImGui::Dummy(ImVec2(0.0f, gap));
  draw_operation_log(std::max(60.0f, ImGui::GetContentRegionAvail().y));
}

void App::draw_flash_panel() {
  const ImGuiStyle& style = ImGui::GetStyle();
  const ImVec2 avail = ImGui::GetContentRegionAvail();
  const float panel_w = avail.x;
  const float btn_h = 34.0f;
  const auto& repo = impl_->root;

  // 底部动作条永远可见：烧录是这一页的主操作，绝不能因为窗口矮一点就要滚动才找得到。
  const float bar_h = btn_h + style.ItemSpacing.y;
  // 内容区高度必须给底部动作条留足位置：面板被压矮时把内容区让出来，
  // 而不是用固定 120px 把「开始烧录」顶到面板外面去。
  const float content_h = std::max(60.0f, avail.y - bar_h);

  ImGui::BeginChild("flash_scroll", ImVec2(0.0f, content_h), ImGuiChildFlags_None,
                    ImGuiWindowFlags_NoScrollWithMouse);
  {
    // 器件/速度只在「连接」面板设置，这里只显示当前值，避免两处各改一样的字段。
    begin_card("flash_target_card", 0.0f);
    section_header(tr("menu_project"));
    kv_row(tr("target_device"), device_);
    kv_row(tr("speed_khz"), std::to_string(speed_khz_));
    text_small(tr("flash_target_hint"));
    end_card();
    space(8);

    begin_card("flash_files_card", 0.0f);
    section_header(tr("target_info"));
    labeled_path_with_browse(
        tr("target_hex"), "##hex", hex_path_, sizeof(hex_path_), tr("browse"), repo,
        [this, repo](std::filesystem::path& p, std::string& e) {
          return pick_hex_file(p, e, repo, std::filesystem::path(hex_path_),
                               tr("pick_hex_title"));
        },
        [this](const std::string& err) {
          log_event(err.empty() ? tr("pick_hex_failed") : err);
        });
    labeled_path_with_browse(
        tr("target_elf"), "##elf", elf_path_, sizeof(elf_path_), tr("browse"), repo,
        [this, repo](std::filesystem::path& p, std::string& e) {
          return pick_elf_file(p, e, repo, std::filesystem::path(elf_path_),
                               tr("pick_elf_title"));
        },
        [this](const std::string& err) {
          log_event(err.empty() ? tr("pick_elf_failed") : err);
        });
    end_card();
    space(8);

    begin_card("flash_options_card", 0.0f);
    section_header(tr("flash_options"));
    draw_checkbox_row_3(tr("opt_erase"), &flash_erase_, tr("opt_verify"), &flash_verify_,
                        tr("opt_run"), &flash_run_, panel_w - 4.0f);
    end_card();

    space(8);
    const float log_h = std::max(90.0f, ImGui::GetContentRegionAvail().y - style.ItemSpacing.y);
    draw_operation_log(log_h);
  }
  ImGui::EndChild();

  // ---- 固定动作条 ----
  const float gap = style.ItemSpacing.x;
  const float dl_w = std::max(110.0f, ImGui::CalcTextSize(tr("opt_download_only")).x + 64.0f);
  ImGui::BeginDisabled(connecting_ || impl_->worker_busy() || state_ == State::Flashing);
  if (secondary_button(tr("opt_download_only"), ImVec2(dl_w, btn_h), Icon::Download)) {
    flash_erase_ = false;
    flash_verify_ = false;
    flash_run_ = false;
  }
  ImGui::EndDisabled();
  ImGui::SameLine(0.0f, gap);
  ImGui::BeginDisabled(connecting_ || impl_->worker_busy() || state_ == State::Flashing);
  if (primary_button(tr("flash_btn"), ImVec2(-1.0f, btn_h), Icon::Bolt)) {
    impl_->stop_monitor();
    impl_->jlink.close();
    target_id_valid_ = false;
    state_ = State::Flashing;
    status_ = tr("state_flashing");
    start_flash_job();
  }
  ImGui::EndDisabled();
}

void App::draw_operation_log(float height) {
  const ImGuiStyle& style = ImGui::GetStyle();
  const float gap = style.ItemSpacing.x;
  const float btn_h = ImGui::GetFrameHeight();
  // 三个次要动作挤成图标按钮：有 tooltip，标题行已经说明这是"操作日志"。
  const float icon_btn_w = btn_h + 10.0f;
  const float total_w = icon_btn_w * 3.0f + gap * 2.0f;

  // 标题和按钮同一行，按钮靠右。
  ImGui::PushStyleColor(ImGuiCol_Text, g_pal.text_muted);
  ImGui::TextUnformatted(tr("log_title"));
  ImGui::PopStyleColor();
  // 右对齐要用"窗口内容区右边界 - 按钮组宽度"作 SameLine 的偏移，
  // 不能拿 GetContentRegionAvail() 拼：SameLine 之后再取，量到的是从标题末尾
  // 到右边的距离，算出来的起点会落到标题身上（按钮压文字）。
  const float content_right = ImGui::GetWindowContentRegionMax().x;
  if (content_right - ImGui::GetCursorPosX() > total_w + 16.0f) {
    ImGui::SameLine(content_right - total_w);
    if (secondary_button("##log_copy", ImVec2(icon_btn_w, btn_h), Icon::Copy)) {
      copy_operation_log();
    }
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip("%s", tr("log_copy"));
    }
    ImGui::SameLine(0.0f, gap);
    if (secondary_button("##log_export", ImVec2(icon_btn_w, btn_h), Icon::Download)) {
      export_operation_log();
    }
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip("%s", tr("log_export"));
    }
    ImGui::SameLine(0.0f, gap);
    if (secondary_button("##log_clear", ImVec2(icon_btn_w, btn_h), Icon::Trash)) {
      clear_operation_log();
    }
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip("%s", tr("log_clear"));
    }
  }

  space(4);
  ImGui::PushFont(g_font_mono);
  ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 8.0f);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(10, 8));
  ImGui::PushStyleColor(ImGuiCol_ChildBg, g_pal.surface);
  ImGui::PushStyleColor(ImGuiCol_Border, g_pal.border);
  ImGui::BeginChild("operation_log", ImVec2(-1.0f, height), ImGuiChildFlags_None,
                    ImGuiWindowFlags_HorizontalScrollbar);
  if (flash_log_.empty()) {
    ImGui::PopFont();
    empty_hint(Icon::Info, tr("log_empty_title"), tr("log_empty_sub"), nullptr);
    ImGui::PushFont(g_font_mono);
  } else {
    const float scroll_max_prev = ImGui::GetScrollMaxY();
    const bool stick_bottom =
        scroll_max_prev <= 0.0f || ImGui::GetScrollY() >= scroll_max_prev - 1.0f;
    {
      // 日志可能上万行，用 clipper 只画可见行。
      ImGuiListClipper clipper;
      clipper.Begin(static_cast<int>(flash_log_.size()));
      while (clipper.Step()) {
        for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
          const std::string& line = flash_log_[static_cast<std::size_t>(i)];
          // 带 [hh:mm:ss] 前缀的是本程序自己的事件，其余是 J-Link 命令行回显。
          // 两者混在一起时，回显会把事件淹没，所以把回显压暗一档。
          const bool is_event = !line.empty() && line[0] == '[';
          if (!is_event) {
            ImGui::PushStyleColor(ImGuiCol_Text, g_pal.text_muted);
          }
          ImGui::TextUnformatted(line.c_str());
          if (!is_event) {
            ImGui::PopStyleColor();
          }
        }
      }
    }
    if (stick_bottom) {
      ImGui::SetScrollHereY(1.0f);
    }
  }
  ImGui::EndChild();
  ImGui::PopStyleColor(2);
  ImGui::PopStyleVar(2);
  ImGui::PopFont();
}

void App::draw_rtt_panel() {
  const ImVec2 avail = ImGui::GetContentRegionAvail();
  const ImGuiStyle& style = ImGui::GetStyle();
  const float gap = style.ItemSpacing.x;
  const float row_w = avail.x;
  const float btn_h = 26.0f;
  // 底部 2~3 行：过滤框 + 发送框（+ 多通道时的发送通道选择）。
  const int footer_rows = rtt_channels_.size() > 1 ? 3 : 2;
  const float footer_h = ImGui::GetFrameHeight() * static_cast<float>(footer_rows) +
                         style.ItemSpacing.y * static_cast<float>(footer_rows + 1) + 4.0f;

  // 标题 + 右侧图标按钮（和日志面板保持同一套排版）
  const float icon_btn_w = ImGui::GetFrameHeight() + 10.0f;
  const float total_w = icon_btn_w * 3.0f + gap * 2.0f;
  ImGui::PushStyleColor(ImGuiCol_Text, g_pal.text_muted);
  ImGui::TextUnformatted("RTT");
  ImGui::PopStyleColor();
  const float line_start = ImGui::GetCursorPosX();
  (void)line_start;
  const float content_right = ImGui::GetWindowContentRegionMax().x;
  if (content_right - ImGui::GetCursorPosX() > total_w + 16.0f) {
    ImGui::SameLine(content_right - total_w);
    if (secondary_button("##rtt_clear", ImVec2(icon_btn_w, ImGui::GetFrameHeight()), Icon::Trash)) {
      rtt_text_.clear();
      std::lock_guard<std::mutex> lock(impl_->rtt_mu);
      impl_->rtt_accum.clear();
      ++rtt_revision_;
    }
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip("%s", tr("rtt_clear"));
    }
    ImGui::SameLine(0.0f, gap);
    if (secondary_button("##rtt_save", ImVec2(icon_btn_w, ImGui::GetFrameHeight()), Icon::Save)) {
      export_rtt_log();
    }
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip("%s", tr("rtt_save"));
    }
    ImGui::SameLine(0.0f, gap);
    if (secondary_button("##rtt_opts", ImVec2(icon_btn_w, ImGui::GetFrameHeight()), Icon::Chart)) {
      ImGui::OpenPopup("###rtt_opts_popup");
    }
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip("%s", tr("rtt_options"));
    }
  }

  // 显示选项：时间戳 / 十六进制 / 暂停 / 重新扫描通道
  if (ImGui::BeginPopup("###rtt_opts_popup")) {
    ImGui::TextDisabled("%s", tr("rtt_options"));
    ImGui::Separator();
    // 用 Checkbox 而不是 MenuItem：MenuItem 点一下就关掉 popup，想同时开
    // "时间戳 + 十六进制" 得反复打开菜单，很别扭。
    if (ImGui::Checkbox(tr("rtt_timestamps"), &rtt_timestamp_)) {
      ++rtt_revision_;  // 切模式后重新切行，历史行不需要重排
    }
    if (ImGui::Checkbox(tr("rtt_hex"), &rtt_hex_)) {
      ++rtt_revision_;
    }
    ImGui::Checkbox(tr("rtt_pause"), &rtt_paused_);
    ImGui::Separator();
    if (ImGui::MenuItem(tr("rtt_rescan"), nullptr, false, impl_->jlink.is_open())) {
      scan_rtt_channels();
    }
    ImGui::EndPopup();
  }

  // 通道开关：自动扫描到的 RTT 通道，勾上就收。只有一个通道时这行没意义，省掉。
  if (rtt_channels_.size() > 1) {
    ImGui::TextDisabled("%s", tr("rtt_channel"));
    int mask = 0;
    for (std::size_t i = 0; i < rtt_channels_.size() && i < rtt_chan_on_.size(); ++i) {
      ImGui::SameLine();
      ImGui::PushID(static_cast<int>(i));
      bool on = rtt_chan_on_[i];
      char label[64];
      std::snprintf(label, sizeof(label), "%d", rtt_channels_[i].index);
      if (ImGui::Checkbox(label, &on)) {
        rtt_chan_on_[i] = on;
      }
      if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("%s  (%u B up)", rtt_channels_[i].name.c_str(),
                          static_cast<unsigned>(rtt_channels_[i].up_size));
      }
      if (rtt_chan_on_[i] && rtt_channels_[i].index >= 0 && rtt_channels_[i].index < 8) {
        mask |= (1 << rtt_channels_[i].index);
      }
      ImGui::PopID();
    }
    impl_->rtt_chan_mask.store(mask);
  }

  const std::string shown = filtered_rtt_text();
  // 切行只在文本或过滤器变化时做一次：旧实现每帧对整段文本（最多 256KB）做
  // CalcTextSize + TextUnformatted，RTT 刷屏时帧率会塌到个位数。
  const std::string filter_now = rtt_filter_;
  if (rtt_lines_revision_ != rtt_revision_ || rtt_lines_filter_ != filter_now) {
    rtt_lines_.clear();
    std::size_t pos = 0;
    while (pos <= shown.size()) {
      const std::size_t nl = shown.find('\n', pos);
      const std::size_t end = nl == std::string::npos ? shown.size() : nl;
      rtt_lines_.emplace_back(shown.substr(pos, end - pos));
      if (nl == std::string::npos) {
        break;
      }
      pos = nl + 1;
    }
    if (rtt_lines_.empty()) {
      rtt_lines_.emplace_back();
    }
    rtt_lines_revision_ = rtt_revision_;
    rtt_lines_filter_ = filter_now;
  }

  ImGui::PushFont(g_font_mono);
  ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 8.0f);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(10, 8));
  ImGui::PushStyleColor(ImGuiCol_ChildBg, g_pal.surface);
  // 底部的过滤/发送两行永远贴面板底：面板再矮也不能被挤到窗口外面去
  // （1366x768 最大化时旧版把 Send 按钮压到了任务栏下面，点都点不到）。
  const float body_top = ImGui::GetCursorPosY();
  const float panel_bottom = ImGui::GetWindowHeight() - style.WindowPadding.y;
  // 面板矮到连底部两行都放不下时，宁可不画过滤/发送行（日志占满），
  // 也不要把它们画到面板下边界外面去 —— 那样既点不到又遮挡相邻面板。
  const bool footer_fits =
      (panel_bottom - footer_h - style.ItemSpacing.y) >= body_top + 28.0f;
  const float footer_top =
      footer_fits ? (panel_bottom - footer_h - style.ItemSpacing.y) : panel_bottom;
  const float log_h = std::max(28.0f, footer_top - body_top - style.ItemSpacing.y);
  ImGui::BeginChild("rtt", ImVec2(0.0f, log_h), ImGuiChildFlags_None,
                    ImGuiWindowFlags_HorizontalScrollbar);
  if (shown.empty()) {
    ImGui::PopFont();
    empty_hint(Icon::Wave, tr("rtt_empty_title"), tr("rtt_empty_sub"), nullptr);
    ImGui::PushFont(g_font_mono);
  } else {
    const float scroll_max_prev = ImGui::GetScrollMaxY();
    const bool stick_bottom =
        scroll_max_prev <= 0.0f || ImGui::GetScrollY() >= scroll_max_prev - 1.0f;
    {
      // 不换行 + 虚拟化：只绘制滚动进视野的行，长日志也不再拖慢整帧。
      ImGuiListClipper clipper;
      clipper.Begin(static_cast<int>(rtt_lines_.size()));
      while (clipper.Step()) {
        for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
          ImGui::TextUnformatted(rtt_lines_[static_cast<std::size_t>(i)].c_str());
        }
      }
    }
    if (stick_bottom) {
      ImGui::SetScrollHereY(1.0f);
    }
  }
  ImGui::EndChild();
  ImGui::PopStyleColor();
  ImGui::PopStyleVar(2);
  ImGui::PopFont();

  if (footer_fits) {
    ImGui::SetCursorPosY(footer_top);
    // 多通道时先选发送目标（下行通道），否则默认 0 号。
    if (rtt_channels_.size() > 1) {
      ImGui::TextDisabled("%s", tr("rtt_send_channel"));
      ImGui::SameLine();
      ImGui::SetNextItemWidth(-1.0f);
      char cur[32];
      std::snprintf(cur, sizeof(cur), "%d", rtt_tx_chan_);
      if (ImGui::BeginCombo("##rtt_tx_chan", cur, ImGuiComboFlags_HeightSmall)) {
        for (std::size_t i = 0; i < rtt_channels_.size(); ++i) {
          const int idx = rtt_channels_[i].index;
          char item[96];
          std::snprintf(item, sizeof(item), "%d  %s", idx, rtt_channels_[i].name.c_str());
          const bool sel = (idx == rtt_tx_chan_);
          if (ImGui::Selectable(item, sel)) {
            rtt_tx_chan_ = idx;
          }
          if (sel) ImGui::SetItemDefaultFocus();
        }
        ImGui::EndCombo();
      }
    }
    ImGui::TextDisabled("%s", tr("rtt_filter"));
    ImGui::SetNextItemWidth(-1.0f);
    ImGui::InputTextWithHint("##rtt_filter", tr("rtt_filter_hint"), rtt_filter_,
                             sizeof(rtt_filter_));
    draw_input_with_button(
        "##rtt_in", rtt_input_, sizeof(rtt_input_), tr("send"), "send",
        [this]() {
          std::string s = rtt_input_;
          s.push_back('\n');
          impl_->jlink.rtt_write(static_cast<std::uint32_t>(rtt_tx_chan_), s.c_str(),
                                 static_cast<int>(s.size()));
          rtt_input_[0] = '\0';
        },
        tr("rtt_send_hint"));
  }
}

namespace {
ImVec4 scope_trace_color(std::size_t idx) {
  const float hue = static_cast<float>(idx % 12) / 12.0f;
  return ImColor::HSV(hue, 0.75f, 0.95f);
}

bool symbol_matches_filter(const ElfScopeSymbol& sym, const std::string& needle_lower) {
  if (needle_lower.empty()) {
    return true;
  }
  auto has = [&](const std::string& s) {
    std::string t = s;
    for (char& c : t) {
      c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return t.find(needle_lower) != std::string::npos;
  };
  return has(sym.name) || has(sym.source_file) || has(sym.section == 'B' ? "bss" : "data");
}

struct ScopeVarTreeNode {
  std::map<std::string, ScopeVarTreeNode> children;
  std::vector<std::size_t> leaves;
};

void split_path_segments(const std::string& path, char sep, std::vector<std::string>& out) {
  out.clear();
  std::size_t start = 0;
  while (start <= path.size()) {
    const std::size_t pos = path.find(sep, start);
    const std::size_t end = pos == std::string::npos ? path.size() : pos;
    if (end > start) {
      out.push_back(path.substr(start, end - start));
    }
    if (pos == std::string::npos) {
      break;
    }
    start = pos + 1;
  }
}

void scope_tree_insert(ScopeVarTreeNode& node, const std::vector<std::string>& segments,
                       std::size_t pos, std::size_t sym_index) {
  if (pos >= segments.size()) {
    node.leaves.push_back(sym_index);
    return;
  }
  scope_tree_insert(node.children[segments[pos]], segments, pos + 1, sym_index);
}

void build_scope_var_tree(const std::vector<ElfScopeSymbol>& symbols, ScopeVarTreeNode& root) {
  root.children.clear();
  root.leaves.clear();
  std::vector<std::string> segments;
  std::unordered_set<std::uint32_t> used_addr;
  for (std::size_t i = 0; i < symbols.size(); ++i) {
    if (!used_addr.insert(symbols[i].address).second) {
      continue;
    }
    segments.clear();
    const std::string src =
        symbols[i].source_file.empty() ? "globals" : symbols[i].source_file;
    std::vector<std::string> src_parts;
    split_path_segments(src, '/', src_parts);
    segments.insert(segments.end(), src_parts.begin(), src_parts.end());
    std::vector<std::string> name_parts;
    split_path_segments(symbols[i].name, '.', name_parts);
    segments.insert(segments.end(), name_parts.begin(), name_parts.end());
    if (!segments.empty()) {
      scope_tree_insert(root, segments, 0, i);
    }
  }
}

std::size_t scope_tree_leaf_count(const ScopeVarTreeNode& node) {
  std::size_t n = node.leaves.size();
  for (const auto& [_, child] : node.children) {
    n += scope_tree_leaf_count(child);
  }
  return n;
}

bool scope_tree_matches_filter(const ScopeVarTreeNode& node,
                               const std::vector<ElfScopeSymbol>& symbols,
                               const std::string& filt_lower) {
  for (std::size_t idx : node.leaves) {
    if (idx < symbols.size() && symbol_matches_filter(symbols[idx], filt_lower)) {
      return true;
    }
  }
  for (const auto& [_, child] : node.children) {
    if (scope_tree_matches_filter(child, symbols, filt_lower)) {
      return true;
    }
  }
  return false;
}

struct ScopePickerState {
  std::vector<ScopeChannelDef>* channels = nullptr;
  bool* any_added = nullptr;
};

bool try_pick_scope_symbol(ScopePickerState& st, const ElfScopeSymbol& sym) {
  if (st.channels == nullptr || st.channels->size() >= kMaxScopeChannels) {
    return false;
  }
  for (const auto& ch : *st.channels) {
    if (ch.name == sym.name) {
      return false;
    }
  }
  st.channels->push_back(symbol_to_channel(sym));
  if (st.any_added != nullptr) {
    *st.any_added = true;
  }
  return true;
}

bool draw_scope_var_leaf(const ElfScopeSymbol& sym, int depth, ScopePickerState& st) {
  ImGui::TableNextRow();
  ImGui::TableNextColumn();
  if (depth > 0) {
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() +
                         static_cast<float>(depth) * ImGui::GetStyle().IndentSpacing);
  }
  if (ImGui::Selectable(sym.name.c_str(), false)) {
    if (try_pick_scope_symbol(st, sym)) {
      return true;
    }
  }
  if (ImGui::IsItemHovered()) {
    ImGui::SetTooltip("%s\n%s", sym.name.c_str(), sym.source_file.c_str());
  }
  ImGui::TableNextColumn();
  ImGui::Text("0x%08X", sym.address);
  ImGui::TableNextColumn();
  ImGui::Text("%u", sym.size);
  return false;
}

bool draw_scope_var_tree_node(ScopeVarTreeNode& node, const std::string& label, int depth,
                              const std::vector<ElfScopeSymbol>& symbols,
                              const std::string& filt_lower, ScopePickerState& st) {
  if (!scope_tree_matches_filter(node, symbols, filt_lower)) {
    return false;
  }

  bool added = false;

  // Leaf-only segment: one table row (no extra TreeNode folder with the same name).
  if (node.children.empty()) {
    ImGui::PushID(label.c_str());
    for (std::size_t idx : node.leaves) {
      if (idx >= symbols.size() || !symbol_matches_filter(symbols[idx], filt_lower)) {
        continue;
      }
      if (draw_scope_var_leaf(symbols[idx], depth, st)) {
        added = true;
      }
    }
    ImGui::PopID();
    return added;
  }

  const std::size_t count = scope_tree_leaf_count(node);
  const std::string title = label + " (" + std::to_string(count) + ")";

  ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_OpenOnArrow | ImGuiTreeNodeFlags_SpanAllColumns;
  if (depth < 2) {
    flags |= ImGuiTreeNodeFlags_DefaultOpen;
  }

  ImGui::TableNextRow();
  ImGui::TableNextColumn();
  ImGui::PushID(label.c_str());
  const bool open = ImGui::TreeNodeEx(title.c_str(), flags);
  if (open) {
    for (auto& [child_name, child] : node.children) {
      if (draw_scope_var_tree_node(child, child_name, depth + 1, symbols, filt_lower, st)) {
        added = true;
      }
    }
    for (std::size_t idx : node.leaves) {
      if (idx >= symbols.size() || !symbol_matches_filter(symbols[idx], filt_lower)) {
        continue;
      }
      if (draw_scope_var_leaf(symbols[idx], depth + 1, st)) {
        added = true;
      }
    }
    ImGui::TreePop();
  }
  ImGui::PopID();
  return open || added;
}

}  // namespace

void App::start_terminal() {
  std::string err;
  term_.stop();
  term_lines_.clear();
  std::filesystem::path cwd = impl_->root;
  if (!term_.start(term_shell_, cwd, err)) {
    term_lines_.push_back(std::string(tr("term_start_failed")) + " " + err);
    log_event(term_lines_.back());
    return;
  }
  term_lines_.push_back(std::string(tr("term_started")) + " " + display_path(cwd));
  term_scroll_to_bottom_ = true;
  term_refocus_ = true;
}

void App::terminal_send_input() {
  std::string line = term_input_;
  if (line.empty()) return;
  // 先把输入回显到终端里（shell 自己也会回显一部分，但管道模式下它不回显，
  // 所以这里补一行 "> cmd"，看起来才像真终端）。
  term_lines_.push_back(std::string("> ") + line);
  if (!term_.running()) {
    start_terminal();
  }
  std::string payload = line;
  payload += "\r\n";
  if (!term_.send(payload)) {
    term_lines_.push_back(tr("term_not_running"));
  }
  term_input_[0] = '\0';
  term_scroll_to_bottom_ = true;
  term_refocus_ = true;
}

void App::draw_terminal_panel() {
  // 第一次显示这个面板就把 shell 起起来：用户不会先去点「启动」。
  if (!term_started_once_) {
    term_started_once_ = true;
    if (!term_.running()) {
      start_terminal();
    }
  }

  // 收输出：reader 线程只管塞队列，这里每帧取空一次。
  for (std::string& l : term_.take_lines()) {
    term_lines_.push_back(std::move(l));
  }
  if (term_lines_.size() > 4000) {
    term_lines_.erase(term_lines_.begin(),
                      term_lines_.begin() + static_cast<std::ptrdiff_t>(term_lines_.size() - 4000));
  }

  const ImGuiStyle& style = ImGui::GetStyle();
  const float gap = style.ItemSpacing.x;
  const float footer_h = ImGui::GetFrameHeight() + style.ItemSpacing.y;
  const float btn_w = ImGui::GetFrameHeight() + 10.0f;

  // 标题行：终端 + [shell 选择] + 右侧 [清空][复制][重启]
  ImGui::PushStyleColor(ImGuiCol_Text, g_pal.text_muted);
  ImGui::TextUnformatted("Terminal");
  ImGui::PopStyleColor();

  const float content_right = ImGui::GetWindowContentRegionMax().x;
  const float total_w = btn_w * 3.0f + gap * 2.0f;
  if (content_right - ImGui::GetCursorPosX() > total_w + 16.0f) {
    ImGui::SameLine(content_right - total_w);
    if (secondary_button("##term_clear", ImVec2(btn_w, ImGui::GetFrameHeight()), Icon::Trash)) {
      term_lines_.clear();
      term_.clear_output();
      term_scroll_to_bottom_ = true;
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("term_clear"));
    ImGui::SameLine(0.0f, gap);
    if (secondary_button("##term_copy", ImVec2(btn_w, ImGui::GetFrameHeight()), Icon::Copy)) {
      std::string all;
      for (const std::string& l : term_lines_) {
        all += l;
        all.push_back('\n');
      }
      ImGui::SetClipboardText(all.c_str());
      log_event(tr("term_copy_done"));
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("term_copy"));
    ImGui::SameLine(0.0f, gap);
    if (secondary_button("##term_restart", ImVec2(btn_w, ImGui::GetFrameHeight()), Icon::Refresh)) {
      start_terminal();
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("term_restart"));
  }

  // shell 选择 + 运行状态
  {
    const char* cur = term_shell_ == md::TerminalSession::Shell::PowerShell ? tr("term_shell_ps")
                                                                            : tr("term_shell_cmd");
    ImGui::SetNextItemWidth(150.0f);
    if (ImGui::BeginCombo("##term_shell", cur, ImGuiComboFlags_HeightSmall)) {
      if (ImGui::Selectable(tr("term_shell_cmd"), term_shell_ == md::TerminalSession::Shell::Cmd)) {
        term_shell_ = md::TerminalSession::Shell::Cmd;
        start_terminal();
      }
      if (ImGui::Selectable(tr("term_shell_ps"),
                            term_shell_ == md::TerminalSession::Shell::PowerShell)) {
        term_shell_ = md::TerminalSession::Shell::PowerShell;
        start_terminal();
      }
      ImGui::EndCombo();
    }
    ImGui::SameLine();
    status_pill(term_.running() ? tr("term_running") : tr("term_stopped"),
                term_.running() ? g_pal.success : g_pal.warn);
    if (!term_.running()) {
      ImGui::SameLine();
      if (secondary_button(tr("term_start"), ImVec2(0.0f, 0.0f), Icon::Play)) {
        start_terminal();
      }
    }
  }

  // 输出区（等宽 + 虚拟化 + 贴底）
  const float body_top = ImGui::GetCursorPosY();
  const float panel_bottom = ImGui::GetWindowHeight() - style.WindowPadding.y;
  const float log_h = std::max(40.0f, panel_bottom - footer_h - body_top - style.ItemSpacing.y);
  ImGui::PushFont(g_font_mono);
  ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 8.0f);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(10, 8));
  ImGui::PushStyleColor(ImGuiCol_ChildBg, g_pal.surface);
  ImGui::BeginChild("term_out", ImVec2(0.0f, log_h), ImGuiChildFlags_None,
                    ImGuiWindowFlags_HorizontalScrollbar);
  const float scroll_max_prev = ImGui::GetScrollMaxY();
  const bool stick = term_scroll_to_bottom_ || scroll_max_prev <= 0.0f ||
                     ImGui::GetScrollY() >= scroll_max_prev - 1.0f;
  if (term_lines_.empty()) {
    ImGui::PopFont();
    empty_hint(Icon::Bolt, tr("term_empty_title"), tr("term_empty_sub"), nullptr);
    ImGui::PushFont(g_font_mono);
  } else {
    ImGuiListClipper clipper;
    clipper.Begin(static_cast<int>(term_lines_.size()));
    while (clipper.Step()) {
      for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
        const std::string& l = term_lines_[static_cast<std::size_t>(i)];
        if (!l.empty() && l[0] == '>') {
          ImGui::PushStyleColor(ImGuiCol_Text, g_pal.accent);
          ImGui::TextUnformatted(l.c_str());
          ImGui::PopStyleColor();
        } else {
          ImGui::TextUnformatted(l.c_str());
        }
      }
    }
    if (stick) {
      ImGui::SetScrollHereY(1.0f);
    }
  }
  ImGui::EndChild();
  ImGui::PopStyleColor();
  ImGui::PopStyleVar(2);
  ImGui::PopFont();
  term_scroll_to_bottom_ = false;

  // 输入行：回车发送，发完把焦点留在输入框（终端的基本手感）。
  if (term_refocus_) {
    ImGui::SetKeyboardFocusHere();
    term_refocus_ = false;
  }
  ImGui::SetNextItemWidth(-1.0f);
  const bool submitted = ImGui::InputTextWithHint(
      "##term_in", tr("term_hint"), term_input_, sizeof(term_input_),
      ImGuiInputTextFlags_EnterReturnsTrue);
  if (ImGui::IsItemActive()) {
    term_scroll_to_bottom_ = false;  // 正在打字时不要把滚动条拽走
  }
  if (submitted) {
    terminal_send_input();
    ImGui::SetKeyboardFocusHere(-1);  // 下一帧重新聚焦，连续敲命令不用再点
  }
}

void App::draw_scope_var_picker() {
  if (open_scope_var_picker_) {
    ImGui::OpenPopup("###scope_var_modal");
    open_scope_var_picker_ = false;
    // 打开时只尝试解析一次：旧版在弹窗里每帧调 load_scope_symbols_from_elf()，
    // 解析失败就每帧写一行日志，几秒钟就把操作日志刷满，还白烧 CPU。
    scope_symbols_tried_ = false;
  }

  // 固定初始尺寸，不用 AutoFit：窗口内容高度依赖"可用高度"（列表吃掉剩余空间），
  // 而 AutoFit 又依赖内容尺寸，两者会互相锁死——弹窗会缩成 30px 宽的一条竖条。
  // 给了显式尺寸后，用户拖动右下角放大时是"列表变长"，不会再留一片空白。
  ImGui::SetNextWindowSize(ImVec2(660.0f, 480.0f), ImGuiCond_Appearing);
  if (!ImGui::BeginPopupModal(tr("scope_pick_title"), nullptr,
                              ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoSavedSettings)) {
    return;
  }

  if (ImGui::IsWindowAppearing()) {
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    const ImVec2 target(660.0f, 480.0f);
    ImGui::SetWindowPos(ImVec2(vp->Pos.x + (vp->Size.x - target.x) * 0.5f,
                               vp->Pos.y + (vp->Size.y - target.y) * 0.5f));
  }

  // 自绘标题行：标题 + 右上角关闭。
  {
    const float close_w = ImGui::GetFrameHeight() + 10.0f;
    ImGui::PushStyleColor(ImGuiCol_Text, g_pal.text);
    ImGui::TextUnformatted(tr("scope_pick_heading"));
    ImGui::PopStyleColor();
    if (ImGui::GetWindowContentRegionMax().x - ImGui::GetCursorPosX() > close_w + 16.0f) {
      ImGui::SameLine(ImGui::GetWindowContentRegionMax().x - close_w);
      if (secondary_button("##scope_pick_close", ImVec2(close_w, ImGui::GetFrameHeight()),
                           Icon::X)) {
        ImGui::CloseCurrentPopup();
      }
      if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("%s", tr("close"));
      }
    }
    ImGui::Separator();
  }

  if (!scope_symbols_tried_) {
    scope_symbols_tried_ = true;
    scope_symbols_tried_path_ = elf_path_;
    if (impl_->scope_symbols.empty()) {
      load_scope_symbols_from_elf();
    }
  }

  ImGui::PushTextWrapPos(0.0f);
  ImGui::TextDisabled("%s: %s", tr("target_elf"), elf_path_);
  ImGui::PopTextWrapPos();
  ImGui::SetNextItemWidth(-1.0f);
  ImGui::InputTextWithHint("##scope_filt", tr("scope_filter_hint"), scope_sym_filter_,
                           sizeof(scope_sym_filter_));
  const std::string filt_lower = [&]() {
    std::string s = scope_sym_filter_;
    for (char& c : s) {
      c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return s;
  }();

  // 列表高度跟随窗口：拖大弹窗时是"列表变长"，而不是在内容下面留一大片空白。
  // 旧写法固定 300px，往右下角一拖就是半个窗口的空洞。
  const float footer_h = ImGui::GetFrameHeightWithSpacing();
  const float list_h =
      std::max(160.0f, ImGui::GetContentRegionAvail().y - footer_h - ImGui::GetStyle().ItemSpacing.y);
  const ImVec2 list_size(-1.0f, list_h);
  static ScopeVarTreeNode tree_root;
  if (impl_->scope_var_tree_dirty) {
    build_scope_var_tree(impl_->scope_symbols, tree_root);
    impl_->scope_var_tree_dirty = false;
  }

  if (impl_->scope_symbols.empty()) {
    ImGui::BeginChild("scope_pick_list", list_size, ImGuiChildFlags_Borders);
    ImGui::TextDisabled("%s", tr("scope_symbols_empty"));
    ImGui::Spacing();
    ImGui::PushStyleColor(ImGuiCol_Text, g_pal.text_muted);
    ImGui::TextWrapped("%s", tr("scope_symbols_empty_help"));
    ImGui::PopStyleColor();
    ImGui::Spacing();
    if (ImGui::Button(tr("scope_symbols_pick_elf"), ImVec2(160.0f, 0.0f))) {
      std::filesystem::path picked;
      std::string err;
      if (pick_elf_file(picked, err, impl_->root, std::filesystem::path(elf_path_),
                        tr("pick_elf_title")) == FilePickResult::Selected) {
        snprintf(elf_path_, sizeof(elf_path_), "%s", picked.string().c_str());
        sync_project_from_ui();
        scope_symbols_tried_ = false;
        load_scope_symbols_from_elf();
      } else if (!err.empty()) {
        log_event(err);
      }
    }
    ImGui::EndChild();
  } else {
    // 列宽不做可拖：三列内容固定（名称/地址/大小），拖一下只会把某一列拉成
    // 一大片空白，对选择变量没有任何帮助。
    const ImGuiTableFlags table_flags =
        ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY |
        ImGuiTableFlags_SizingStretchProp;
    if (ImGui::BeginTable("scope_sym_table", 3, table_flags, list_size)) {
      ImGui::TableSetupScrollFreeze(0, 1);
      ImGui::TableSetupColumn(tr("scope_col_name"), ImGuiTableColumnFlags_WidthStretch, 0.0f, 0);
      ImGui::TableSetupColumn(tr("scope_col_addr"), ImGuiTableColumnFlags_WidthFixed, 88.0f, 1);
      ImGui::TableSetupColumn(tr("scope_col_size"), ImGuiTableColumnFlags_WidthFixed, 52.0f, 2);
      ImGui::TableHeadersRow();

      bool any_added = false;
      ScopePickerState pick_st{&impl_->scope_channels, &any_added};
      for (auto& [child_name, child] : tree_root.children) {
        draw_scope_var_tree_node(child, child_name, 0, impl_->scope_symbols, filt_lower, pick_st);
      }
      if (any_added) {
        sync_scope_channels_to_reader();
        reset_scope_plot_view();
      }
      ImGui::EndTable();
    }
  }

  if (ImGui::Button(tr("scope_reload_elf"), ImVec2(120.0f, 0))) {
    scope_symbols_tried_ = false;
    load_scope_symbols_from_elf();
  }
  ImGui::SameLine();
  if (ImGui::Button(tr("close"), ImVec2(120.0f, 0))) {
    ImGui::CloseCurrentPopup();
  }
  ImGui::EndPopup();
}

void App::draw_scope_panel() {
  const ImGuiStyle& style = ImGui::GetStyle();
  const float btn_h = ImGui::GetFrameHeight();
  const float row_h = btn_h + style.CellPadding.y * 2.0f;
  const std::size_t ch_count = impl_->scope_channels.size();
  constexpr float kScopeChTableVisibleRows = 5.0f;
  const float ch_table_h = row_h * (1.0f + kScopeChTableVisibleRows);
  const float right_footer_h = btn_h + style.ItemSpacing.y + ch_table_h + style.ItemSpacing.y;
  const float left_footer_h =
      btn_h + style.ItemSpacing.y * 5.0f + btn_h * 3.5f + style.ItemSpacing.y;
  const float footer_min_h = std::max(left_footer_h, right_footer_h) + style.ItemSpacing.y;
  const float panel_h = ImGui::GetContentRegionAvail().y;
  constexpr float kHSplitterH = 7.0f;
  constexpr float kMinPlotH = 80.0f;

  float plot_h = panel_h * scope_plot_split_;
  if (panel_h > footer_min_h + kMinPlotH + kHSplitterH) {
    plot_h = std::clamp(plot_h, kMinPlotH, panel_h - footer_min_h - kHSplitterH);
  }

  if (state_ == State::Monitoring) {
    const auto now = std::chrono::steady_clock::now();
    if (now - last_scope_log_tp_ >= std::chrono::seconds(2)) {
      log_scope_sample_snapshot();
      last_scope_log_tp_ = now;
    }
  }

  if (!freeze_scope_) {
    static int refresh_ctr = 0;
    if ((++refresh_ctr % scope_refresh_div_) == 0) {
      constexpr std::size_t kMaxPlot = 4000;
      impl_->ring.snapshot(plot_ch_, kMaxPlot);
      plot_trace_names_.clear();
      for (const auto& ch : impl_->scope_channels) {
        if (ch.enabled) {
          plot_trace_names_.push_back(ch.name);
        }
      }
      const std::size_t n = plot_ch_.empty() ? 0 : plot_ch_[0].size();
      plot_x_.resize(n);
      for (std::size_t i = 0; i < n; ++i) {
        plot_x_[i] = static_cast<float>(i);
      }
      if (!scope_auto_follow_ && !scope_plot_limits_valid_ && n > 0) {
        auto_fit_scope_plot();
        scope_limits_applied_ = false;
      }
    }
  }

  ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 10.0f);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(10, 8));
  ImGui::PushStyleColor(ImGuiCol_ChildBg, g_pal.surface);
  ImGui::BeginChild("scope_plot_wrap", ImVec2(-1.0f, plot_h), ImGuiChildFlags_None,
                    ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
  ImGui::PushID("scope_plot_ctx");
  static ImVec2 scope_ctx_press_pos{};
  ImVec2 plot_size = ImGui::GetContentRegionAvail();
  plot_size.y -= ImGui::GetFrameHeightWithSpacing();
  if (plot_size.x < 64.0f) {
    plot_size.x = 64.0f;
  }
  if (plot_size.y < 64.0f) {
    plot_size.y = 64.0f;
  }

  ImPlotFlags plot_flags = ImPlotFlags_NoMenus;
  if (scope_plot_crosshair_) {
    plot_flags |= ImPlotFlags_Crosshairs;
  }
  if (plot_ch_.empty()) {
    // 没有任何通道时画一条 0..1 的空坐标轴只会让人以为"数据是 0"，
    // 直接给一张说明卡：现在缺什么、下一步点哪里。
    empty_hint(Icon::Wave, tr("scope_empty_title"), tr("scope_empty_sub"), nullptr);
  } else if (ImPlot::BeginPlot("##scope", plot_size, plot_flags)) {
    const ImGuiIO& io = ImGui::GetIO();
    if (scope_auto_follow_ && !plot_x_.empty() && io.MouseWheel != 0.0f) {
      const float zoom = scope_axis_wheel_zoom(io.MouseWheel);
      const std::size_t n = plot_x_.size();
      const float x_span_cap = static_cast<float>(std::max<std::size_t>(n, 1));
      // 鼠标在绘图区/轴上滚轮都算：默认 X+Y 一起缩放，Shift 只缩 X，Ctrl 只缩 Y。
      const bool plot_hover = ImPlot::IsPlotHovered() || scope_axis_hover_x_prev_ ||
                              scope_axis_hover_y_prev_;
      if (plot_hover) {
        const bool only_y = io.KeyCtrl && !io.KeyShift;
        const bool only_x = io.KeyShift && !io.KeyCtrl;
        if (!only_y) {
          scope_follow_x_span_ =
              std::clamp(scope_follow_x_span_ * zoom, kScopeFollowXSpanMin, x_span_cap);
          scope_follow_x_ = true;
        }
        if (!only_x) {
          scope_follow_y_scale_ = std::clamp(scope_follow_y_scale_ * zoom, 0.05f, 20.0f);
          scope_follow_y_ = true;
        }
        scope_limits_applied_ = false;
      }
    }

    ImPlot::SetupAxes(tr("plot_sample"), tr("plot_value"), ImPlotAxisFlags_None,
                      ImPlotAxisFlags_None);

    if (scope_auto_follow_ && !plot_x_.empty()) {
      if (scope_follow_x_) {
        update_scope_follow_limits(true, false);
        ImPlot::SetupAxisLimits(ImAxis_X1, scope_x_min_, scope_x_max_, ImPlotCond_Always);
      }
      if (scope_follow_y_) {
        update_scope_follow_limits(false, true);
        ImPlot::SetupAxisLimits(ImAxis_Y1, scope_y_min_, scope_y_max_, ImPlotCond_Always);
      }
    } else if (!scope_auto_follow_ && !scope_plot_limits_valid_) {
      const double xmax = plot_x_.empty() ? 1000.0 : static_cast<double>(plot_x_.size());
      ImPlot::SetupAxisLimits(ImAxis_X1, 0, xmax, ImPlotCond_Once);
      ImPlot::SetupAxisLimits(ImAxis_Y1, scope_y_min_, scope_y_max_, ImPlotCond_Once);
    } else if (!scope_auto_follow_ && !scope_limits_applied_) {
      ImPlot::SetupAxisLimits(ImAxis_X1, scope_x_min_, scope_x_max_, ImPlotCond_Once);
      ImPlot::SetupAxisLimits(ImAxis_Y1, scope_y_min_, scope_y_max_, ImPlotCond_Once);
      scope_limits_applied_ = true;
    }

    const ImPlotLineFlags flags = ImPlotLineFlags_SkipNaN;
    if (!plot_x_.empty() && !plot_ch_.empty()) {
      const int n = static_cast<int>(plot_x_.size());
      for (std::size_t c = 0; c < plot_ch_.size() && c < plot_trace_names_.size(); ++c) {
        if (plot_ch_[c].size() < static_cast<std::size_t>(n)) {
          continue;
        }
        ImPlot::SetNextLineStyle(scope_trace_color(c), 1.5f);
        ImPlot::PlotLine(plot_trace_names_[c].c_str(), plot_x_.data(), plot_ch_[c].data(), n,
                         flags);
      }
    }

    scope_axis_hover_x_prev_ = ImPlot::IsAxisHovered(ImAxis_X1);
    scope_axis_hover_y_prev_ = ImPlot::IsAxisHovered(ImAxis_Y1);
    const bool plot_hovered_now = ImPlot::IsPlotHovered();
    // 关闭自动跟随后，ImPlot 自己只做等比缩放（X+Y）；Shift/Ctrl 的单轴缩放
    // 要在这里接管：把"不该动"的那一轴按同样的倍率还原回去。
    if (!scope_auto_follow_ && io.MouseWheel != 0.0f &&
        (plot_hovered_now || scope_axis_hover_x_prev_ || scope_axis_hover_y_prev_)) {
      const bool only_y_mod = io.KeyCtrl && !io.KeyShift;
      const bool only_x_mod = io.KeyShift && !io.KeyCtrl;
      if (only_x_mod || only_y_mod) {
        const float z = scope_axis_wheel_zoom(io.MouseWheel);
        if (z > 0.0f) {
          const ImPlotRect lim = ImPlot::GetPlotLimits(ImAxis_X1, ImAxis_Y1);
          if (only_x_mod) {
            const double c = (lim.Y.Min + lim.Y.Max) * 0.5;
            const double h = (lim.Y.Max - lim.Y.Min) * 0.5 / z;
            ImPlot::SetupAxisLimits(ImAxis_Y1, c - h, c + h, ImGuiCond_Always);
          } else {
            const double c = (lim.X.Min + lim.X.Max) * 0.5;
            const double h = (lim.X.Max - lim.X.Min) * 0.5 / z;
            ImPlot::SetupAxisLimits(ImAxis_X1, c - h, c + h, ImGuiCond_Always);
          }
        }
      }
    }
    const bool plot_ctx_target =
        plot_hovered_now || scope_axis_hover_x_prev_ || scope_axis_hover_y_prev_;
    if (scope_auto_follow_ && (scope_follow_x_ || scope_follow_y_)) {
      scope_plot_handle_user_input();
    }
    ImPlot::EndPlot();

    if (plot_ctx_target && ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
      scope_ctx_press_pos = ImGui::GetMousePos();
    }
    if (plot_ctx_target && ImGui::IsMouseReleased(ImGuiMouseButton_Right)) {
      const ImVec2 pos = ImGui::GetMousePos();
      const ImVec2 drag(pos.x - scope_ctx_press_pos.x, pos.y - scope_ctx_press_pos.y);
      if (ImLengthSqr(drag) < 100.0f) {
        ImGui::OpenPopup("scope_plot_ctx");
      }
    }
    draw_scope_plot_context_menu();
  }
  ImGui::PopID();
  ImGui::EndChild();
  ImGui::PopStyleColor();
  ImGui::PopStyleVar(2);

  // 分隔条自己画线：原来是一个完全透明的按钮，用户看不到"这里能拖"，而且面板太矮
  // 时拖不动也不给任何反馈（只会以为鼠标坏了）。
  const bool split_enabled = panel_h > footer_min_h + kMinPlotH + kHSplitterH;
  const ImVec2 split_pos = ImGui::GetCursorScreenPos();
  const float split_w = ImGui::GetContentRegionAvail().x;
  ImGui::InvisibleButton("##scope_hsplit", ImVec2(split_w, kHSplitterH));
  const bool split_hovered = ImGui::IsItemHovered();
  const bool split_active = ImGui::IsItemActive();
  if (split_active && split_enabled) {
    plot_h += ImGui::GetIO().MouseDelta.y;
    plot_h = std::clamp(plot_h, kMinPlotH, panel_h - footer_min_h - kHSplitterH);
    scope_plot_split_ = plot_h / panel_h;
  }
  if (split_hovered || split_active) {
    if (split_enabled) {
      ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeNS);
    } else {
      ImGui::SetMouseCursor(ImGuiMouseCursor_NotAllowed);
      ImGui::SetTooltip("%s", tr("splitter_need_height"));
    }
  }
  {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float line_y = split_pos.y + kHSplitterH * 0.5f;
    const bool hot = split_hovered || split_active;
    const ImU32 col = ImGui::GetColorU32(hot ? ImGuiCol_SeparatorActive : ImGuiCol_Separator);
    dl->AddLine(ImVec2(split_pos.x + 2.0f, line_y), ImVec2(split_pos.x + split_w - 2.0f, line_y),
                col, hot ? std::max(2.0f, kHSplitterH * 0.5f) : 1.0f);
  }

  const float footer_h = std::max(1.0f, panel_h - plot_h - kHSplitterH);
  ImGui::BeginChild("scope_footer", ImVec2(-1.0f, footer_h), ImGuiChildFlags_None);
  const float footer_w = ImGui::GetContentRegionAvail().x;
  const float footer_inner_h = ImGui::GetContentRegionAvail().y;
  constexpr float kSplitterW = 5.0f;
  constexpr float kMinLeft = 200.0f;
  constexpr float kMinRight = 260.0f;

  float left_w = footer_w * scope_footer_split_;
  if (footer_w > kMinLeft + kMinRight + kSplitterW) {
    left_w = std::clamp(left_w, kMinLeft, footer_w - kMinRight - kSplitterW);
  } else {
    left_w = footer_w * scope_footer_split_;
  }

  ImGui::BeginChild("scope_f_left", ImVec2(left_w, footer_inner_h), ImGuiChildFlags_None);
  ImGui::Checkbox(tr("freeze"), &freeze_scope_);
  ImGui::SameLine();
  if (ImGui::Checkbox(tr("scope_auto_follow"), &scope_auto_follow_)) {
    if (scope_auto_follow_) {
      scope_follow_x_ = true;
      scope_follow_y_ = true;
      scope_follow_x_span_ = kScopeFollowXSpanDefault;
      scope_follow_y_scale_ = 1.0f;
      scope_limits_applied_ = false;
    }
  }
  // 三个工具按钮统一宽度、统一风格（图标 + 文字），英文长标签也不会把表格挤走。
  {
    const ImGuiStyle& fstyle = ImGui::GetStyle();
    const char* labels[3] = {tr("scope_pick_vars"), tr("scope_reset_view"), tr("export_csv")};
    const Icon icons[3] = {Icon::Search, Icon::Refresh, Icon::Download};
    float widest = 0.0f;
    for (const char* label : labels) {
      widest = std::max(widest, ImGui::CalcTextSize(label).x);
    }
    const float icon_w = ImGui::GetFontSize() * 0.95f + 7.0f;
    const float btn_w = widest + icon_w + fstyle.FramePadding.x * 2.0f + 10.0f;
    bool row_has_button = false;
    auto flow_button = [&](int idx) -> bool {
      if (row_has_button && ImGui::GetContentRegionAvail().x >= btn_w + fstyle.ItemSpacing.x) {
        ImGui::SameLine();
      }
      const bool pressed = secondary_button(labels[idx], ImVec2(btn_w, btn_h), icons[idx]);
      row_has_button = true;
      return pressed;
    };
    if (flow_button(0)) {
      if (elf_path_[0] == '\0') {
        log_event(tr("scope_need_elf"));
      }
      open_scope_var_picker_ = true;
    }
    if (flow_button(1)) {
      scope_auto_follow_ = true;
      reset_scope_plot_view();
    }
    if (flow_button(2)) {
      export_scope_csv();
    }
  }

  // 采样统计：用彩色小圆点代替 "ok=.. drop=.. ring=.." 的裸文本。
  {
    char buf[96];
    std::snprintf(buf, sizeof(buf), "ok %llu",
                  static_cast<unsigned long long>(impl_->hss.frames_ok()));
    status_pill(buf, g_pal.success);
    ImGui::SameLine();
    std::snprintf(buf, sizeof(buf), "drop %llu",
                  static_cast<unsigned long long>(impl_->hss.frames_drop()));
    status_pill(buf, impl_->hss.frames_drop() > 0 ? g_pal.warn : g_pal.text_muted);
    ImGui::SameLine();
    std::snprintf(buf, sizeof(buf), "ring %zu", impl_->ring.count());
    status_pill(buf, g_pal.text_muted);
  }
  const std::string hss_err = impl_->hss.last_error();
  if (!hss_err.empty()) {
    ImGui::TextColored(ImVec4(1.0f, 0.45f, 0.35f, 1.0f), "%s", hss_err.c_str());
  }
  if (impl_->hss.values_look_stale()) {
    ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.25f, 1.0f), "%s", tr("scope_stale_warn"));
  }
  ImGui::EndChild();

  ImGui::SameLine(0.0f, 0.0f);
  {
    // 竖直分隔条也自己画线（和上面的水平分隔条一致）：透明按钮用户看不到"这里能拖"。
    const ImVec2 vsplit_pos = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton("##scope_footer_split", ImVec2(kSplitterW, footer_inner_h));
    const bool vsplit_hovered = ImGui::IsItemHovered();
    const bool vsplit_active = ImGui::IsItemActive();
    if (vsplit_active && footer_w > kMinLeft + kMinRight + kSplitterW) {
      left_w += ImGui::GetIO().MouseDelta.x;
      left_w = std::clamp(left_w, kMinLeft, footer_w - kMinRight - kSplitterW);
      scope_footer_split_ = left_w / footer_w;
    }
    if (vsplit_hovered || vsplit_active) {
      ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
    }
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float line_x = vsplit_pos.x + kSplitterW * 0.5f;
    const bool hot = vsplit_hovered || vsplit_active;
    const ImU32 col = ImGui::GetColorU32(hot ? ImGuiCol_SeparatorActive : ImGuiCol_Separator);
    dl->AddLine(ImVec2(line_x, vsplit_pos.y + 4.0f),
                ImVec2(line_x, vsplit_pos.y + footer_inner_h - 4.0f), col,
                hot ? 2.0f : 1.0f);
  }

  ImGui::SameLine(0.0f, 0.0f);
  const float right_w = std::max(1.0f, footer_w - left_w - kSplitterW);
  ImGui::BeginChild("scope_f_right", ImVec2(right_w, footer_inner_h), ImGuiChildFlags_None);
  ImGui::TextDisabled("%s (%zu)", tr("scope_active_traces"), ch_count);
  const ImVec2 right_avail = ImGui::GetContentRegionAvail();
  const float ch_table_outer_h = std::max(row_h * 2.0f, right_avail.y);
  // 不加 Resizable：与「选择变量」表格一致 —— 拖动列边界只会把内容挤到一边、
  // 留出一大片空白，而这个表的四列宽度本来就由内容决定，没有手动调的需求。
  const ImGuiTableFlags ch_table_flags =
      ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY |
      ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_HighlightHoveredColumn |
      ImGuiTableFlags_PadOuterX;

  int remove_at = -1;
  if (ImGui::BeginTable("scope_ch_live", 4, ch_table_flags,
                        ImVec2(right_avail.x, ch_table_outer_h))) {
    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableSetupColumn(tr("scope_col_show"), ImGuiTableColumnFlags_WidthFixed, 40.0f, 0);
    ImGui::TableSetupColumn(tr("scope_col_name"), ImGuiTableColumnFlags_WidthStretch, 2.0f, 1);
    ImGui::TableSetupColumn(tr("scope_col_value"), ImGuiTableColumnFlags_WidthStretch, 1.0f, 2);
    ImGui::TableSetupColumn("##act", ImGuiTableColumnFlags_WidthFixed, 56.0f, 3);
    ImGui::TableHeadersRow();

    // 每帧只拷一次实时值，避免表格逐行取快照（每次都加锁 + 拷贝）。
    const std::vector<float> live_vals = impl_->hss.last_values();
    const bool have_live = !live_vals.empty() && impl_->hss.frames_ok() > 0;
    std::size_t vi = 0;
    for (int i = 0; i < static_cast<int>(impl_->scope_channels.size()); ++i) {
      auto& ch = impl_->scope_channels[static_cast<std::size_t>(i)];
      ImGui::TableNextRow();
      ImGui::PushID(i);
      ImGui::TableNextColumn();
      if (ImGui::Checkbox("##en", &ch.enabled)) {
        sync_scope_channels_to_reader();
      }
      ImGui::TableNextColumn();
      {
        const float name_w = ImGui::GetContentRegionAvail().x;
        if (name_w > 1.0f) {
          ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + name_w);
        }
        ImGui::TextUnformatted(ch.name.c_str());
        ImGui::PopTextWrapPos();
      }
      ImGui::TableNextColumn();
      if (ch.enabled && have_live && vi < live_vals.size()) {
        ImGui::Text("%.6g", static_cast<double>(live_vals[vi]));
        ++vi;
      } else {
        ImGui::TextDisabled("\xe2\x80\x94");  // em dash
      }
      ImGui::TableNextColumn();
      if (ImGui::SmallButton(tr("scope_remove"))) {
        remove_at = i;
      }
      ImGui::PopID();
    }
    ImGui::EndTable();
  }
  ImGui::EndChild();

  if (footer_w > 1.0f) {
    scope_footer_split_ = left_w / footer_w;
  }
  ImGui::EndChild();

  if (panel_h > 1.0f) {
    scope_plot_split_ = plot_h / panel_h;
  }

  if (remove_at >= 0) {
    impl_->scope_channels.erase(impl_->scope_channels.begin() + remove_at);
    sync_scope_channels_to_reader();
    reset_scope_plot_view();
  }
}

void App::draw_dock_panels() {
  // ImGui 要求 Begin/End 严格配对：Begin 返回 false（面板被折叠/剔除）时仍然必须 End。
  // 旧写法在 begin_panel 内部提前 return，得到 false 就跳过 End，一折叠面板就报
  // "Missing End()"。
  struct Panel {
    const char* title_key;
    const char* dock_id;
    bool* open;
    void (App::*draw)();
  };
  const Panel panels[] = {
      {"panel_connection", "panel_conn", &show_connection_, &App::draw_connection_panel},
      {"tab_flash", "panel_flash", &show_flash_, &App::draw_flash_panel},
      {"tab_rtt", "panel_rtt", &show_rtt_, &App::draw_rtt_panel},
      {"tab_scope", "panel_scope", &show_scope_, &App::draw_scope_panel},
      {"tab_term", "panel_term", &show_terminal_, &App::draw_terminal_panel},
  };
  for (const Panel& p : panels) {
    if (p.open != nullptr && !*p.open) {
      continue;  // 用户点了关闭：本帧不 Begin，也就不需要 End。
    }
    const bool visible = begin_panel(p.title_key, p.dock_id, p.open);
    if (visible) {
      (this->*p.draw)();
    }
    ImGui::End();
  }
}

void App::frame() {
  if (!impl_) {
    return;
  }

  ImGui_ImplOpenGL3_NewFrame();
  ImGui_ImplGlfw_NewFrame();
  ImGui::NewFrame();

  poll_backend();

  const ImGuiViewport* vp = ImGui::GetMainViewport();
  ImGui::SetNextWindowPos(vp->WorkPos);
  ImGui::SetNextWindowSize(vp->WorkSize);
  ImGui::SetNextWindowViewport(vp->ID);
  ImGui::Begin("SimpleDebug##Host", nullptr,
               ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                   ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse |
                   ImGuiWindowFlags_NoBringToFrontOnFocus |
                   ImGuiWindowFlags_NoNavFocus | ImGuiWindowFlags_NoDocking |
                   ImGuiWindowFlags_MenuBar);

  draw_menu_bar();

  const ImGuiID dockspace_id = ImGui::GetID("MainDockSpace");
  const ImVec2 dock_size = ImGui::GetContentRegionAvail();
  ImGui::DockSpace(dockspace_id, dock_size);
  setup_default_dock_layout(dockspace_id, dock_size);

  ImGui::End();

  draw_empty_dock_hints(dockspace_id);
  draw_dock_panels();
  draw_scope_var_picker();

  ImGui::Render();
}

}  // namespace md
