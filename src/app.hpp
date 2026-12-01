#pragma once

#include <chrono>
#include <array>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

#include "jlink_drv.hpp"
#include "terminal.hpp"
#include "project.hpp"
#include "scope_channel.hpp"

struct GLFWwindow;
struct ImVec2;
using ImGuiID = unsigned int;

namespace md {

class App {
public:
  // 在 init() 之前调用：指定仓库根目录（--root 参数）。
  void set_root_hint(const std::filesystem::path& root);

  bool init(GLFWwindow* window);
  void shutdown();

  void frame();
  void apply_ui_scale(float ui_scale);
  void framebuffer_clear_color(float& r, float& g, float& b) const;

private:
  void apply_theme();
  void setup_default_dock_layout(ImGuiID dockspace_id, const ImVec2& size);
  // 恢复默认停靠布局（菜单项与"空区域"提示窗共用）。
  void reset_dock_layout();
  // 给被拖空的停靠节点挂一个提示窗口，顺手提供重置入口。
  void draw_empty_dock_hints(ImGuiID dockspace_id);
  void draw_menu_bar();
  void draw_dock_panels();
  void draw_connection_panel();
  void draw_flash_panel();
  void draw_device_selector();
  void draw_rtt_panel();
  void draw_scope_panel();
  void draw_scope_var_picker();
  void draw_operation_log(float height);
  void copy_operation_log();
  void export_operation_log();
  void clear_operation_log();
  void poll_backend();

  bool begin_panel(const char* title_key, const char* dock_id, bool* open);
  std::string panel_window_name(const char* title_key, const char* dock_id) const;
  void focus_panel(const char* title_key, const char* dock_id);

  void log_event(const std::string& msg);
  std::string operation_log_text() const;
  void log_scope_sample_snapshot();
  void start_flash_job();
  void sync_project_from_ui();
  void sync_ui_from_project();
  void load_ui_prefs();
  void save_ui_prefs();

  // 后台任务：J-Link 的连接、器件列表导入都会阻塞几秒到几十秒，
  // 全部丢到工作线程，UI 只显示「连接中…」和进度，不再假死。
  void start_worker(const std::string& kind, std::function<bool(std::string&)> fn,
                       int timeout_ms = 8000);
  void poll_worker();
  void recover_abandoned_connect();
  void begin_connect();
  void import_device_list();

  bool load_project_file(const std::filesystem::path& path);
  bool save_project_file(const std::filesystem::path& path);
  void export_scope_csv();
  void export_rtt_log();
  std::string filtered_rtt_text() const;
  void load_scope_symbols_from_elf();
  void sync_scope_channels_to_reader();
  void reset_scope_plot_view();
  void auto_fit_scope_plot();
  void update_scope_follow_limits(bool update_x, bool update_y);
  void scope_plot_handle_user_input();
  void draw_scope_plot_context_menu();

  enum class State { Disconnected, Connected, Monitoring, Flashing };

  State state_ = State::Disconnected;
  bool freeze_scope_ = false;
  bool scope_auto_follow_ = true;
  bool scope_follow_x_ = true;
  bool scope_follow_y_ = true;
  float scope_follow_x_span_ = 1000.0f;  // initial visible samples; zoom range [min, all data]
  float scope_follow_y_scale_ = 1.0f;
  bool scope_axis_hover_x_prev_ = false;
  bool scope_axis_hover_y_prev_ = false;
  bool scope_plot_crosshair_ = true;
  float scope_footer_split_ = 0.38f;
  float scope_plot_split_ = 0.68f;
  int lang_idx_ = 0;
  int theme_idx_ = 0;  // 0 = dark, 1 = light
  int scope_refresh_div_ = 2;

  bool show_connection_ = true;
  bool show_flash_ = true;
  bool show_rtt_ = true;
  bool show_scope_ = true;
  bool show_terminal_ = true;
  bool dock_layout_built_ = false;

  char scope_sym_filter_[128]{};
  char device_[96]{};
  char device_filter_[96]{};
  char hex_path_[512]{};
  char elf_path_[512]{};
  char script_path_[512]{};
  char rtt_input_[256]{};
  char rtt_filter_[128]{};

  int speed_khz_ = 4000;
  bool flash_erase_ = true;
  bool flash_verify_ = true;
  bool flash_run_ = true;

  std::uint32_t target_id_ = 0;
  bool target_id_valid_ = false;

  std::string ini_path_;
  std::string status_;
  std::string rtt_text_;
  std::vector<std::string> flash_log_;

  // ---- RTT ----
  // 固件里开出来的通道（SEGGER_RTT_CB 里解析出来的），空表示还没扫描/没找到。
  std::vector<md::RttChannel> rtt_channels_;
  // 每个通道是否接收（列表最多 8 个，UI 用复选框控制）。
  std::array<bool, 8> rtt_chan_on_{};
  bool rtt_chan_ready_ = false;   // 扫描过一次（成功或失败），避免每帧重扫
  int rtt_tx_chan_ = 0;           // 发送到哪个通道
  bool rtt_timestamp_ = false;    // 行首加 [hh:mm:ss.mmm]
  bool rtt_hex_ = false;          // 按十六进制显示（协议包分析）
  bool rtt_paused_ = false;       // 暂停刷新（后台继续收，恢复后一次性补上）
  void scan_rtt_channels();       // 调驱动扫描 + 更新 UI 状态 + 写日志

  // ---- 内嵌终端 ----
  md::TerminalSession term_;
  md::TerminalSession::Shell term_shell_ = md::TerminalSession::Shell::Cmd;
  std::vector<std::string> term_lines_;
  char term_input_[1024] = {};
  std::string term_cwd_;          // 当前工作目录（启动时写进 shell）
  bool term_scroll_to_bottom_ = true;
  bool term_refocus_ = true;
  bool term_started_once_ = false;
  void start_terminal();          // 起 shell（已在跑就先停）
  void terminal_send_input();     // 把 term_input_ 送进 shell 并回显一行 "> ..."
  void draw_terminal_panel();

  // RTT 文本每变一次就 +1；面板只在变化时重新切行，避免每帧对几百 KB 文本做一遍解析。
  std::uint64_t rtt_revision_ = 0;
  std::uint64_t rtt_lines_revision_ = 0;
  std::vector<std::string> rtt_lines_;
  std::string rtt_lines_filter_ = "\x01";

  std::vector<float> plot_x_;
  std::vector<std::vector<float>> plot_ch_;
  std::vector<std::string> plot_trace_names_;

  bool open_scope_var_picker_ = false;
  // 选择变量弹窗只在打开的那一帧尝试解析一次 ELF，失败就停手；否则每帧重载
  // 会既刷屏日志又白白吃掉 CPU（旧版就是每帧 log_event 一次）。
  bool scope_symbols_tried_ = false;
  std::string scope_symbols_tried_path_;
  bool scope_plot_limits_valid_ = false;
  bool scope_limits_applied_ = false;
  double scope_x_min_ = 0.0;
  double scope_x_max_ = 1000.0;
  double scope_y_min_ = -1.0;
  double scope_y_max_ = 1.0;
  std::chrono::steady_clock::time_point last_scope_log_tp_{};

  GLFWwindow* window_ = nullptr;
  float ui_scale_ = 1.0f;
  bool renderer_inited_ = false;

  // 后台任务状态（见 start_worker）。connecting_ 用于把「连接中…」显示在状态徽章上。
  bool connecting_ = false;
  // 连接超时被放弃后置位：如果驱动迟到地成功打开，用来把状态补回来。
  bool connect_abandoned_ = false;
  bool importing_devices_ = false;

  class Impl;
  Impl* impl_ = nullptr;
};

}  // namespace md
