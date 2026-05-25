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
#include "project.hpp"
#include "scope_ring.hpp"

#include <cstdio>
#include <fstream>
#include <functional>
#include <iomanip>

namespace md {

namespace {
std::filesystem::path repo_root() {
  auto p = std::filesystem::current_path();
  if (std::filesystem::exists(p / "debug" / "flash.jlink")) {
    return p;
  }
  if (std::filesystem::exists(p.parent_path() / "debug" / "flash.jlink")) {
    return p.parent_path();
  }
  return p.parent_path().parent_path();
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

void labeled_input_int(const char* label, const char* id, int* value) {
  ImGui::TextUnformatted(label);
  ImGui::SetNextItemWidth(-1.0f);
  ImGui::InputInt(id, value);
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
                            const std::function<void()>& on_button) {
  const float gap = ImGui::GetStyle().ItemSpacing.x;
  const float row_w = ImGui::GetContentRegionAvail().x;
  const ImVec2 btn_sz = text_button_size(button_label, 52.0f);
  const float btn_h = ImGui::GetFrameHeight();

  if (row_w < btn_sz.x + gap + 80.0f) {
    ImGui::SetNextItemWidth(-1.0f);
    ImGui::InputText(input_id, input_buf, input_cap);
    if (ImGui::Button(button_label, ImVec2(-1.0f, btn_h))) {
      on_button();
    }
    return;
  }
  ImGui::SetNextItemWidth(row_w - btn_sz.x - gap);
  ImGui::InputText(input_id, input_buf, input_cap);
  ImGui::SameLine(0.0f, gap);
  ImGui::PushID(button_id);
  if (ImGui::Button(button_label, btn_sz)) {
    on_button();
  }
  ImGui::PopID();
}

// ImGui 默认字体无 CJK。glyph_ranges 须指向静态/持久内存（图集在 Init 时才 Build）。
void load_ui_fonts(float ui_scale) {
  ImGuiIO& io = ImGui::GetIO();
  const float font_size = 15.0f * ui_scale;
  const ImWchar* ranges = io.Fonts->GetGlyphRangesChineseSimplifiedCommon();
  static const ImWchar kBrowseGlyphs[] = {0x6D4F, 0x89C8, 0};  // 浏览

  struct FontCand {
    const char* path;
    int font_no;  // NotoSansCJK TTC: 2 = SC
  };
  static const FontCand kFonts[] = {
      {"/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc", 2},
      {"/usr/share/fonts/truetype/noto/NotoSansCJK-Regular.ttc", 2},
      {"/usr/share/fonts/noto-cjk/NotoSansCJK-Regular.ttc", 2},
      {"/usr/share/fonts/truetype/droid/DroidSansFallbackFull.ttf", 0},
      {"/usr/share/fonts/truetype/wqy/wqy-microhei.ttc", 0},
      {"/usr/share/fonts/truetype/arphic/uming.ttc", 0},
  };

  io.Fonts->Clear();
  io.Fonts->TexDesiredWidth = 8192;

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
  std::filesystem::path generated_script = root / "tool/.generated_flash.jlink";

  JLinkDrv jlink;
  ScopeRing ring;
  HssReader hss{jlink, ring};
  std::vector<ScopeChannelDef> scope_channels;
  std::vector<ElfScopeSymbol> scope_symbols;
  bool scope_var_tree_dirty = true;
  FlashRunner flash;
  JLinkDeviceDatabase devices;

  std::mutex rtt_mu;
  std::string rtt_accum;

  std::thread monitor_thread;
  std::atomic<bool> monitor_stop{false};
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
    // ReadMem 高频会 halt CPU，干扰 FOC 中断更新变量；降低频率并用 ReadMemHW
    const auto period = std::chrono::microseconds(2000);
    while (!monitor_stop.load()) {
      const auto t0 = clock::now();
      hss.poll();
      const int n = jlink.rtt_read(0, buf, static_cast<int>(sizeof(buf) - 1));
      if (n > 0) {
        std::lock_guard<std::mutex> lock(rtt_mu);
        rtt_accum.append(buf, buf + n);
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

void apply_common_style_metrics(ImGuiStyle& s) {
  s.WindowRounding = 3.0f;
  s.FrameRounding = 2.0f;
  s.GrabRounding = 2.0f;
  s.ScrollbarRounding = 2.0f;
  s.WindowPadding = ImVec2(8, 6);
  s.FramePadding = ImVec2(6, 3);
  s.ItemSpacing = ImVec2(5, 4);
  s.ItemInnerSpacing = ImVec2(4, 3);
  s.ScrollbarSize = 10.0f;
  s.GrabMinSize = 8.0f;
  s.TabBarBorderSize = 1.0f;
  s.DockingSeparatorSize = 2.0f;
}

void apply_accent_colors(ImGuiStyle& s, bool dark) {
  const ImVec4 accent = dark ? ImVec4(0.20f, 0.55f, 0.90f, 1.0f)
                               : ImVec4(0.12f, 0.42f, 0.78f, 1.0f);
  s.Colors[ImGuiCol_Header] = accent;
  s.Colors[ImGuiCol_HeaderHovered] =
      dark ? ImVec4(0.28f, 0.62f, 0.95f, 1.0f) : ImVec4(0.22f, 0.52f, 0.88f, 1.0f);
  s.Colors[ImGuiCol_HeaderActive] =
      dark ? ImVec4(0.15f, 0.48f, 0.82f, 1.0f) : ImVec4(0.10f, 0.38f, 0.72f, 1.0f);
  s.Colors[ImGuiCol_TabHovered] = accent;
  if (dark) {
    s.Colors[ImGuiCol_Tab] = ImVec4(0.12f, 0.14f, 0.18f, 1.0f);
    s.Colors[ImGuiCol_TabActive] = ImVec4(0.18f, 0.50f, 0.85f, 1.0f);
    s.Colors[ImGuiCol_TitleBgActive] = ImVec4(0.14f, 0.16f, 0.22f, 1.0f);
  } else {
    s.Colors[ImGuiCol_Tab] = ImVec4(0.82f, 0.85f, 0.90f, 1.0f);
    s.Colors[ImGuiCol_TabActive] = ImVec4(0.72f, 0.80f, 0.94f, 1.0f);
    s.Colors[ImGuiCol_TitleBg] = ImVec4(0.90f, 0.91f, 0.94f, 1.0f);
    s.Colors[ImGuiCol_TitleBgActive] = ImVec4(0.78f, 0.82f, 0.90f, 1.0f);
    s.Colors[ImGuiCol_MenuBarBg] = ImVec4(0.88f, 0.89f, 0.93f, 1.0f);
    s.Colors[ImGuiCol_Border] = ImVec4(0.70f, 0.74f, 0.80f, 0.65f);
    s.Colors[ImGuiCol_Separator] = ImVec4(0.72f, 0.76f, 0.82f, 0.55f);
    s.Colors[ImGuiCol_DockingEmptyBg] = ImVec4(0.88f, 0.89f, 0.92f, 1.0f);
    s.Colors[ImGuiCol_ChildBg] = ImVec4(0.96f, 0.96f, 0.98f, 1.0f);
    s.Colors[ImGuiCol_ScrollbarBg] = ImVec4(0.92f, 0.93f, 0.96f, 1.0f);
  }
}

}  // namespace

void App::apply_theme() {
  ImGuiStyle& s = ImGui::GetStyle();
  const bool dark = (theme_idx_ == 0);
  if (dark) {
    ImGui::StyleColorsDark(&s);
    ImPlot::StyleColorsDark();
  } else {
    ImGui::StyleColorsLight(&s);
    ImPlot::StyleColorsLight();
  }
  apply_common_style_metrics(s);
  apply_accent_colors(s, dark);
}

void App::framebuffer_clear_color(float& r, float& g, float& b) const {
  const ImVec4& bg = ImGui::GetStyle().Colors[ImGuiCol_WindowBg];
  r = bg.x;
  g = bg.y;
  b = bg.z;
}

bool App::init(GLFWwindow* window) {
  impl_ = new Impl();
  impl_->project_path = default_project_path(impl_->root);
  project_set_defaults(impl_->proj, impl_->root);
  impl_->generated_script = impl_->root / "tool/.generated_flash.jlink";
  if (!std::filesystem::exists(impl_->root / "tool")) {
    impl_->generated_script = impl_->root / ".generated_flash.jlink";
  }
  if (std::filesystem::exists(impl_->project_path)) {
    std::string err;
    load_project(impl_->project_path, impl_->proj, err);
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

  if (std::filesystem::exists(impl_->root / "tool")) {
    ini_path_ = (impl_->root / "tool/simple_debug.ini").string();
    const auto legacy_ini = impl_->root / "tool/motor_debug.ini";
    if (!std::filesystem::exists(ini_path_) && std::filesystem::exists(legacy_ini)) {
      ini_path_ = legacy_ini.string();
    }
  } else {
    ini_path_ = "simple_debug.ini";
    if (!std::filesystem::exists(ini_path_) && std::filesystem::exists("motor_debug.ini")) {
      ini_path_ = "motor_debug.ini";
    }
  }
  io.IniFilename = ini_path_.c_str();

  window_ = window;
  glfwSetWindowUserPointer(window, this);
#if GLFW_VERSION_MAJOR > 3 || (GLFW_VERSION_MAJOR == 3 && GLFW_VERSION_MINOR >= 3)
  glfwSetWindowContentScaleCallback(window, glfw_content_scale_callback);
#endif
  apply_ui_scale(window_content_scale(window));
  if (std::fabs(ui_scale_ - 1.0f) < 0.01f) {
    apply_theme();
  }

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
  impl_->stop_monitor();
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
  apply_theme();
  load_ui_fonts(ui_scale);
  if (ui_scale > 1.01f) {
    ImGui::GetStyle().ScaleAllSizes(ui_scale);
  }
  if (renderer_inited_) {
    ImGui_ImplOpenGL3_DestroyFontsTexture();
  }
}

void App::poll_backend() {
  if (!impl_) {
    return;
  }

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
      }
    }
  }

  {
    std::lock_guard<std::mutex> lock(impl_->rtt_mu);
    if (!impl_->rtt_accum.empty()) {
      rtt_text_ += impl_->rtt_accum;
      if (rtt_text_.size() > 256 * 1024) {
        rtt_text_.erase(0, rtt_text_.size() - 128 * 1024);
      }
      impl_->rtt_accum.clear();
    }
  }
}

std::string App::panel_window_name(const char* title_key, const char* dock_id) const {
  return std::string(tr(title_key)) + "##" + dock_id;
}

bool App::begin_panel(const char* title_key, const char* dock_id, bool* open) {
  if (!open || !*open) {
    return false;
  }
  const std::string name = panel_window_name(title_key, dock_id);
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
  std::size_t vi = 0;
  for (const auto& ch : impl_->scope_channels) {
    if (!ch.enabled) {
      continue;
    }
    if (vi >= impl_->hss.last_value_count()) {
      break;
    }
    if (vi > 0) {
      oss << " | ";
    }
    oss << ch.name << '=' << std::setprecision(9) << impl_->hss.last_values()[vi];
    ++vi;
  }
  oss << " (ok=" << impl_->hss.frames_ok() << " drop=" << impl_->hss.frames_drop()
      << " ring=" << impl_->ring.count() << ')';
  log_event(oss.str());
  if (impl_->hss.values_look_stale()) {
    log_event(tr("scope_stale_warn"));
  }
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
  const auto path = impl_->root / "simple_debug_rtt.log";
  std::ofstream out(path);
  if (!out) {
    log_event("RTT save failed");
    return;
  }
  out << rtt_text_;
  log_event(std::string(tr("rtt_save")) + ": " + path.string());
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
  if (!load_elf_scope_symbols(elf, impl_->scope_symbols, err)) {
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
  if (ImGui::MenuItem(tr("scope_ctx_pick_vars"), nullptr, false, false)) {
    open_scope_var_picker_ = true;
  }
  if (ImGui::MenuItem(tr("scope_ctx_reload_elf"), nullptr, false, false)) {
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
  const auto path = impl_->root / "simple_debug_scope.csv";
  std::ofstream out(path);
  if (!out) {
    log_event("CSV export failed");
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
  log_event(std::string(tr("export_csv")) + ": " + path.string());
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

  ImGuiID dock_main = dockspace_id;
  ImGuiID dock_left =
      ImGui::DockBuilderSplitNode(dock_main, ImGuiDir_Left, 0.26f, nullptr, &dock_main);
  ImGuiID dock_bottom =
      ImGui::DockBuilderSplitNode(dock_main, ImGuiDir_Down, 0.32f, nullptr, &dock_main);
  ImGuiID dock_bottom_left =
      ImGui::DockBuilderSplitNode(dock_bottom, ImGuiDir_Left, 0.5f, nullptr, &dock_bottom);

  ImGui::DockBuilderDockWindow(panel_window_name("panel_connection", "panel_conn").c_str(),
                               dock_left);
  ImGui::DockBuilderDockWindow(panel_window_name("tab_flash", "panel_flash").c_str(),
                               dock_bottom_left);
  ImGui::DockBuilderDockWindow(panel_window_name("tab_rtt", "panel_rtt").c_str(), dock_bottom);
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
      ImGui::Separator();
      if (ImGui::MenuItem(tr("reset_layout"))) {
        if (std::filesystem::exists(ini_path_)) {
          std::filesystem::remove(ini_path_);
        }
        dock_layout_built_ = false;
        ImGui::DockBuilderRemoveNode(ImGui::GetID("MainDockSpace"));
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
        apply_theme();
        if (ui_scale_ > 1.01f) {
          ImGui::GetStyle().ScaleAllSizes(ui_scale_);
        }
      }
      if (ImGui::MenuItem(tr("theme_light"), nullptr, theme_idx_ == 1)) {
        theme_idx_ = 1;
        apply_theme();
        if (ui_scale_ > 1.01f) {
          ImGui::GetStyle().ScaleAllSizes(ui_scale_);
        }
      }
      ImGui::EndMenu();
    }
    if (ImGui::BeginMenu(tr("lang"))) {
      if (ImGui::MenuItem("中文", nullptr, lang_idx_ == 0)) {
        lang_idx_ = 0;
        set_lang(Lang::Zh);
      }
      if (ImGui::MenuItem("English", nullptr, lang_idx_ == 1)) {
        lang_idx_ = 1;
        set_lang(Lang::En);
      }
      ImGui::EndMenu();
    }
    ImGui::EndMenuBar();
  }
}

void App::draw_device_selector() {
  auto& db = impl_->devices;
  ImGui::TextUnformatted(tr("target_device"));
  if (db.empty()) {
    ImGui::TextDisabled("%s", tr("device_list_missing"));
    if (ImGui::Button(tr("device_list_import"))) {
      std::string err;
      const auto cache = JLinkDeviceDatabase::default_cache_path(impl_->root);
      if (impl_->devices.export_from_jlink(cache, err)) {
        impl_->devices.set_filter(device_filter_);
        log_event(std::string(tr("device_list_ok")) + " (" +
                  std::to_string(impl_->devices.size()) + ")");
      } else {
        log_event(err);
      }
    }
    ImGui::SetNextItemWidth(-1.0f);
    ImGui::InputText("##device_manual", device_, sizeof(device_));
    return;
  }

  ImGui::SetNextItemWidth(-1.0f);
  if (ImGui::InputTextWithHint("##devfilter", tr("device_filter_hint"), device_filter_,
                               sizeof(device_filter_))) {
    db.set_filter(device_filter_);
  }

  const char* preview = device_[0] != '\0' ? device_ : tr("device_select_hint");
  ImGui::SetNextItemWidth(-1.0f);
  if (ImGui::BeginCombo("##device_combo", preview)) {
    const auto& idxs = db.filtered_indices();
    constexpr int kShowMax = 400;
    const int n = static_cast<int>(idxs.size() > kShowMax ? kShowMax : idxs.size());
    ImGuiListClipper clipper;
    clipper.Begin(n);
    while (clipper.Step()) {
      for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row) {
        const auto& e = db.entries()[static_cast<std::size_t>(idxs[static_cast<std::size_t>(row)])];
        const bool selected = (e.name == device_);
        char label[192];
        snprintf(label, sizeof(label), "%s — %s", e.vendor.c_str(), e.name.c_str());
        if (ImGui::Selectable(label, selected)) {
          snprintf(device_, sizeof(device_), "%s", e.name.c_str());
        }
        if (selected) {
          ImGui::SetItemDefaultFocus();
        }
      }
    }
    if (idxs.size() > kShowMax) {
      ImGui::TextDisabled("%s (%zu)", tr("device_filter_more"),
                          idxs.size() - static_cast<std::size_t>(kShowMax));
    }
    ImGui::EndCombo();
  }

  if (ImGui::Button(tr("device_list_refresh"))) {
    std::string err;
    const auto cache = JLinkDeviceDatabase::default_cache_path(impl_->root);
    if (impl_->devices.export_from_jlink(cache, err)) {
      impl_->devices.set_filter(device_filter_);
      log_event(std::string(tr("device_list_ok")) + " (" +
                std::to_string(impl_->devices.size()) + ")");
    } else {
      log_event(err);
    }
  }
}

void App::draw_connection_panel() {
  const bool session = impl_->jlink.is_open();
  const bool monitoring = state_ == State::Monitoring;
  const bool flashing = state_ == State::Flashing;
  const bool can_monitor = session;
  const float btn_h = ImGui::GetFrameHeight();
  const ImVec2 btn_size(-1.0f, btn_h);

  draw_device_selector();
  labeled_input_int(tr("speed_khz"), "##conn_speed", &speed_khz_);
  if (speed_khz_ < 100) {
    speed_khz_ = 100;
  }
  ImGui::Spacing();

  if (ImGui::Button(tr("connect"), btn_size)) {
    sync_project_from_ui();
    std::string err;
    target_id_valid_ = false;
    log_event(tr("connect"));
    if (!impl_->jlink.load(err)) {
      status_ = err;
      log_event(err);
    } else if (!impl_->jlink.open(err)) {
      status_ = err;
      log_event(err);
    } else if (!impl_->jlink.connect_swd(device_, speed_khz_, err)) {
      status_ = err;
      log_event(err);
      impl_->jlink.close();
    } else {
      std::uint32_t id = 0;
      if (impl_->jlink.read_u32(0xE0042000, id, err)) {
        target_id_ = id;
        target_id_valid_ = true;
      }
      impl_->jlink.reset_and_go(err);
      std::this_thread::sleep_for(std::chrono::milliseconds(200));
      impl_->jlink.rtt_start(err);
      state_ = State::Connected;
      status_ = tr("state_connected");
      log_event(status_);
    }
  }

  ImGui::BeginDisabled(!session);
  if (ImGui::Button(tr("disconnect"), btn_size)) {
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
  if (ImGui::Button(monitoring ? tr("monitor_stop") : tr("monitor_start"),
                    btn_size)) {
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

  ImGui::BeginDisabled(flashing);
  if (ImGui::Button(tr("flash"), btn_size)) {
    show_flash_ = true;
    focus_panel("tab_flash", "panel_flash");
    impl_->stop_monitor();
    impl_->jlink.close();
    state_ = State::Flashing;
    status_ = tr("state_flashing");
    start_flash_job();
  }
  ImGui::EndDisabled();

  ImGui::Spacing();
  ImGui::Separator();
  ImGui::TextDisabled("%s", tr("target_info"));
  const char* sess =
      monitoring ? tr("state_monitoring")
                 : (session ? tr("state_connected") : tr("state_disconnected"));
  ImGui::Text("%s: %s", tr("target_session"), sess);
  ImGui::Text("%s: %s", tr("target_device"), device_);
  if (target_id_valid_) {
    ImGui::Text("%s: 0x%08X", tr("target_id"), target_id_);
  } else {
    ImGui::Text("%s: %s", tr("target_id"), tr("id_unknown"));
  }
  ImGui::TextWrapped("%s: %s", tr("target_hex"), hex_path_);
  ImGui::TextWrapped("%s: %s", tr("target_elf"), elf_path_);
  ImGui::Spacing();
  ImGui::TextWrapped("%s", status_.c_str());

  ImGui::Spacing();
  const float log_h = 140.0f;
  if (ImGui::GetContentRegionAvail().y > log_h + 40.0f) {
    draw_operation_log(log_h);
  }
}

void App::draw_flash_panel() {
  const ImVec2 avail = ImGui::GetContentRegionAvail();
  const float panel_w = avail.x;
  const float ctrl_start_y = ImGui::GetCursorPosY();

  ImGui::TextDisabled("%s", tr("menu_project"));
  draw_device_selector();
  labeled_input_int(tr("speed_khz"), "##speed", &speed_khz_);
  if (speed_khz_ < 100) {
    speed_khz_ = 100;
  }
  const auto& repo = impl_->root;
  labeled_path_with_browse(
      tr("target_hex"), "##hex", hex_path_, sizeof(hex_path_), tr("browse"), repo,
      [&repo](std::filesystem::path& p, std::string& e) {
        return pick_hex_file(p, e, repo);
      },
      [this](const std::string& err) {
        log_event(err.empty() ? tr("pick_hex_failed") : err);
      });
  labeled_path_with_browse(
      tr("target_elf"), "##elf", elf_path_, sizeof(elf_path_), tr("browse"), repo,
      [&repo](std::filesystem::path& p, std::string& e) {
        return pick_elf_file(p, e, repo);
      },
      [this](const std::string& err) {
        log_event(err.empty() ? tr("pick_elf_failed") : err);
      });

  ImGui::Spacing();
  ImGui::TextDisabled("%s", tr("flash_options"));
  draw_checkbox_row_3(tr("opt_erase"), &flash_erase_, tr("opt_verify"), &flash_verify_,
                      tr("opt_run"), &flash_run_, panel_w);

  const float btn_h = ImGui::GetFrameHeight();
  if (ImGui::Button(tr("opt_download_only"), ImVec2(-1.0f, btn_h))) {
    flash_erase_ = false;
    flash_verify_ = false;
    flash_run_ = false;
  }
  if (ImGui::Button(tr("flash_btn"), ImVec2(-1.0f, btn_h))) {
    impl_->stop_monitor();
    impl_->jlink.close();
    target_id_valid_ = false;
    state_ = State::Flashing;
    status_ = tr("state_flashing");
    start_flash_job();
  }

  ImGui::Spacing();
  const float ctrl_h = ImGui::GetCursorPosY() - ctrl_start_y + ImGui::GetStyle().ItemSpacing.y;
  const float log_h = avail.y - ctrl_h;
  draw_operation_log(log_h > 32.0f ? log_h : 32.0f);
}

void App::draw_operation_log(float height) {
  ImGui::TextDisabled("%s", tr("log_title"));
  const float gap = ImGui::GetStyle().ItemSpacing.x;
  const float btn_h = ImGui::GetFrameHeight();
  const float row_w = ImGui::GetContentRegionAvail().x;
  const ImVec2 btn_sz = text_button_size(tr("log_copy"), 52.0f);

  if (row_w < btn_sz.x * 3.0f + gap * 2.0f) {
    if (ImGui::Button(tr("log_copy"), ImVec2(-1.0f, btn_h))) {
      copy_operation_log();
    }
    if (ImGui::Button(tr("log_export"), ImVec2(-1.0f, btn_h))) {
      export_operation_log();
    }
    if (ImGui::Button(tr("log_clear"), ImVec2(-1.0f, btn_h))) {
      clear_operation_log();
    }
  } else {
    if (ImGui::Button(tr("log_copy"), btn_sz)) {
      copy_operation_log();
    }
    ImGui::SameLine(0.0f, gap);
    if (ImGui::Button(tr("log_export"), btn_sz)) {
      export_operation_log();
    }
    ImGui::SameLine(0.0f, gap);
    if (ImGui::Button(tr("log_clear"), btn_sz)) {
      clear_operation_log();
    }
  }

  ImGui::BeginChild("operation_log", ImVec2(-1.0f, height), true,
                    ImGuiWindowFlags_HorizontalScrollbar);
  for (const auto& line : flash_log_) {
    ImGui::TextUnformatted(line.c_str());
  }
  if (ImGui::GetScrollY() >= ImGui::GetScrollMaxY()) {
    ImGui::SetScrollHereY(1.0f);
  }
  ImGui::EndChild();
}

void App::draw_rtt_panel() {
  const ImVec2 avail = ImGui::GetContentRegionAvail();
  const ImGuiStyle& style = ImGui::GetStyle();
  const float gap = style.ItemSpacing.x;
  const float row_w = avail.x;
  const float btn_h = ImGui::GetFrameHeight();
  const float half_w = (row_w - gap) * 0.5f;
  const float footer_h =
      btn_h + style.ItemSpacing.y + btn_h + style.ItemSpacing.y + btn_h + style.ItemSpacing.y * 2.0f;
  const float log_h = std::max(32.0f, avail.y - footer_h);

  const std::string shown = filtered_rtt_text();
  ImGui::BeginChild("rtt", ImVec2(avail.x, log_h), true, ImGuiWindowFlags_HorizontalScrollbar);
  const float scroll_max_prev = ImGui::GetScrollMaxY();
  const bool stick_bottom =
      scroll_max_prev <= 0.0f || ImGui::GetScrollY() >= scroll_max_prev - 1.0f;
  if (!shown.empty()) {
    const float wrap_w = std::max(1.0f, ImGui::GetContentRegionAvail().x);
    const ImVec2 text_sz =
        ImGui::CalcTextSize(shown.c_str(), shown.c_str() + shown.size(), false, wrap_w);
    const float inner_h = ImGui::GetContentRegionAvail().y;
    if (text_sz.y < inner_h) {
      ImGui::Dummy(ImVec2(0.0f, inner_h - text_sz.y));
    }
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + wrap_w);
    ImGui::TextUnformatted(shown.c_str());
    ImGui::PopTextWrapPos();
  }
  if (stick_bottom) {
    ImGui::SetScrollHereY(1.0f);
  }
  ImGui::EndChild();

  if (row_w < 200.0f) {
    if (ImGui::Button(tr("rtt_clear"), ImVec2(-1.0f, btn_h))) {
      rtt_text_.clear();
      std::lock_guard<std::mutex> lock(impl_->rtt_mu);
      impl_->rtt_accum.clear();
    }
    if (ImGui::Button(tr("rtt_save"), ImVec2(-1.0f, btn_h))) {
      export_rtt_log();
    }
  } else {
    if (ImGui::Button(tr("rtt_clear"), ImVec2(half_w, btn_h))) {
      rtt_text_.clear();
      std::lock_guard<std::mutex> lock(impl_->rtt_mu);
      impl_->rtt_accum.clear();
    }
    ImGui::SameLine(0.0f, gap);
    if (ImGui::Button(tr("rtt_save"), ImVec2(half_w, btn_h))) {
      export_rtt_log();
    }
  }
  labeled_input_text(tr("rtt_filter"), "##rtt_filter", rtt_filter_, sizeof(rtt_filter_));

  static const char kSend[] = "Send";
  draw_input_with_button(
      "##rtt_in", rtt_input_, sizeof(rtt_input_), kSend, "send",
      [this]() {
        std::string s = rtt_input_;
        s.push_back('\n');
        impl_->jlink.rtt_write(0, s.c_str(), static_cast<int>(s.size()));
        rtt_input_[0] = '\0';
      });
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

void App::draw_scope_var_picker() {
  if (open_scope_var_picker_) {
    ImGui::OpenPopup("scope_var_modal");
    open_scope_var_picker_ = false;
  }

  ImGui::SetNextWindowSize(ImVec2(640.0f, 560.0f), ImGuiCond_FirstUseEver);
  if (!ImGui::BeginPopupModal("scope_var_modal", nullptr, ImGuiWindowFlags_None)) {
    return;
  }

  if (impl_->scope_symbols.empty()) {
    load_scope_symbols_from_elf();
  }

  ImGui::TextDisabled("%s: %s", tr("target_elf"), elf_path_);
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

  const float list_h = ImGui::GetContentRegionAvail().y - ImGui::GetFrameHeightWithSpacing() * 2.0f;
  const ImVec2 list_size(-1.0f, list_h > 120.0f ? list_h : 120.0f);
  static ScopeVarTreeNode tree_root;
  if (impl_->scope_var_tree_dirty) {
    build_scope_var_tree(impl_->scope_symbols, tree_root);
    impl_->scope_var_tree_dirty = false;
  }

  if (impl_->scope_symbols.empty()) {
    ImGui::BeginChild("scope_pick_list", list_size, true);
    ImGui::TextDisabled("%s", tr("scope_symbols_empty"));
    ImGui::EndChild();
  } else {
    const ImGuiTableFlags table_flags =
        ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY |
        ImGuiTableFlags_Resizable | ImGuiTableFlags_SizingStretchProp;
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
  constexpr float kHSplitterH = 5.0f;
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

  ImGui::BeginChild("scope_plot_wrap", ImVec2(-1.0f, plot_h), ImGuiChildFlags_None);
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
  if (ImPlot::BeginPlot("##scope", plot_size, plot_flags)) {
    const ImGuiIO& io = ImGui::GetIO();
    if (scope_auto_follow_ && !plot_x_.empty() && io.MouseWheel != 0.0f) {
      const float zoom = scope_axis_wheel_zoom(io.MouseWheel);
      const std::size_t n = plot_x_.size();
      const float x_span_cap = static_cast<float>(std::max<std::size_t>(n, 1));
      if (scope_axis_hover_x_prev_) {
        scope_follow_x_span_ =
            std::clamp(scope_follow_x_span_ * zoom, kScopeFollowXSpanMin, x_span_cap);
      } else if (scope_axis_hover_y_prev_) {
        scope_follow_y_scale_ = std::clamp(scope_follow_y_scale_ * zoom, 0.05f, 20.0f);
      }
    }

    ImPlot::SetupAxes("sample", "value", ImPlotAxisFlags_None, ImPlotAxisFlags_None);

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

  const ImVec4* sep_cols = style.Colors;
  ImGui::PushStyleColor(ImGuiCol_Button, sep_cols[ImGuiCol_Separator]);
  ImGui::PushStyleColor(ImGuiCol_ButtonHovered, sep_cols[ImGuiCol_SeparatorHovered]);
  ImGui::PushStyleColor(ImGuiCol_ButtonActive, sep_cols[ImGuiCol_SeparatorActive]);
  ImGui::Button("##scope_hsplit", ImVec2(-1.0f, kHSplitterH));
  if (ImGui::IsItemActive() && panel_h > footer_min_h + kMinPlotH + kHSplitterH) {
    plot_h += ImGui::GetIO().MouseDelta.y;
    plot_h = std::clamp(plot_h, kMinPlotH, panel_h - footer_min_h - kHSplitterH);
    scope_plot_split_ = plot_h / panel_h;
  }
  if (ImGui::IsItemHovered() || ImGui::IsItemActive()) {
    ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeNS);
  }
  ImGui::PopStyleColor(3);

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
  ImGui::SameLine();
  if (ImGui::Button(tr("scope_pick_vars"), ImVec2(0, btn_h))) {
    open_scope_var_picker_ = true;
  }
  ImGui::SameLine();
  if (ImGui::Button(tr("scope_reset_view"), ImVec2(0, btn_h))) {
    scope_auto_follow_ = true;
    reset_scope_plot_view();
  }
  ImGui::SameLine();
  if (ImGui::Button(tr("export_csv"), ImVec2(0, btn_h))) {
    export_scope_csv();
  }

  ImGui::TextWrapped("ok=%llu drop=%llu ring=%zu",
                     static_cast<unsigned long long>(impl_->hss.frames_ok()),
                     static_cast<unsigned long long>(impl_->hss.frames_drop()),
                     impl_->ring.count());
  if (!impl_->hss.last_error().empty()) {
    ImGui::TextColored(ImVec4(1.0f, 0.45f, 0.35f, 1.0f), "%s", impl_->hss.last_error().c_str());
  }
  if (impl_->hss.values_look_stale()) {
    ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.25f, 1.0f), "%s", tr("scope_stale_warn"));
  }
  ImGui::EndChild();

  ImGui::SameLine(0.0f, 0.0f);
  ImGui::PushStyleColor(ImGuiCol_Button, sep_cols[ImGuiCol_Separator]);
  ImGui::PushStyleColor(ImGuiCol_ButtonHovered, sep_cols[ImGuiCol_SeparatorHovered]);
  ImGui::PushStyleColor(ImGuiCol_ButtonActive, sep_cols[ImGuiCol_SeparatorActive]);
  ImGui::Button("##scope_footer_split", ImVec2(kSplitterW, footer_inner_h));
  if (ImGui::IsItemActive() && footer_w > kMinLeft + kMinRight + kSplitterW) {
    left_w += ImGui::GetIO().MouseDelta.x;
    left_w = std::clamp(left_w, kMinLeft, footer_w - kMinRight - kSplitterW);
    scope_footer_split_ = left_w / footer_w;
  }
  if (ImGui::IsItemHovered() || ImGui::IsItemActive()) {
    ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
  }
  ImGui::PopStyleColor(3);

  ImGui::SameLine(0.0f, 0.0f);
  const float right_w = std::max(1.0f, footer_w - left_w - kSplitterW);
  ImGui::BeginChild("scope_f_right", ImVec2(right_w, footer_inner_h), ImGuiChildFlags_None);
  ImGui::TextDisabled("%s (%zu)", tr("scope_active_traces"), ch_count);
  const ImVec2 right_avail = ImGui::GetContentRegionAvail();
  const float ch_table_outer_h = std::max(row_h * 2.0f, right_avail.y);
  const ImGuiTableFlags ch_table_flags =
      ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY |
      ImGuiTableFlags_Resizable | ImGuiTableFlags_SizingStretchProp |
      ImGuiTableFlags_HighlightHoveredColumn;

  int remove_at = -1;
  if (ImGui::BeginTable("scope_ch_live", 4, ch_table_flags,
                        ImVec2(right_avail.x, ch_table_outer_h))) {
    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableSetupColumn(tr("scope_col_show"), ImGuiTableColumnFlags_WidthFixed, 40.0f, 0);
    ImGui::TableSetupColumn(tr("scope_col_name"), ImGuiTableColumnFlags_WidthStretch, 2.0f, 1);
    ImGui::TableSetupColumn(tr("scope_col_value"), ImGuiTableColumnFlags_WidthStretch, 1.0f, 2);
    ImGui::TableSetupColumn("##act", ImGuiTableColumnFlags_WidthFixed, 56.0f, 3);
    ImGui::TableHeadersRow();

    const bool have_live =
        impl_->hss.last_value_count() > 0 && impl_->hss.frames_ok() > 0;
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
      if (ch.enabled && have_live && vi < impl_->hss.last_value_count()) {
        ImGui::Text("%.6g", static_cast<double>(impl_->hss.last_values()[vi]));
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
  if (begin_panel("panel_connection", "panel_conn", &show_connection_)) {
    draw_connection_panel();
    ImGui::End();
  }
  if (begin_panel("tab_flash", "panel_flash", &show_flash_)) {
    draw_flash_panel();
    ImGui::End();
  }
  if (begin_panel("tab_rtt", "panel_rtt", &show_rtt_)) {
    draw_rtt_panel();
    ImGui::End();
  }
  if (begin_panel("tab_scope", "panel_scope", &show_scope_)) {
    draw_scope_panel();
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

  draw_dock_panels();
  draw_scope_var_picker();

  ImGui::Render();
}

}  // namespace md
