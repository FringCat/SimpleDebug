#pragma once

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include "project.hpp"
#include "scope_channel.hpp"

struct GLFWwindow;
struct ImVec2;
using ImGuiID = unsigned int;

namespace md {

class App {
public:
  bool init(GLFWwindow* window);
  void shutdown();

  void frame();
  void apply_ui_scale(float ui_scale);
  void framebuffer_clear_color(float& r, float& g, float& b) const;

private:
  void apply_theme();
  void setup_default_dock_layout(ImGuiID dockspace_id, const ImVec2& size);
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

  std::vector<float> plot_x_;
  std::vector<std::vector<float>> plot_ch_;
  std::vector<std::string> plot_trace_names_;

  bool open_scope_var_picker_ = false;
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

  class Impl;
  Impl* impl_ = nullptr;
};

}  // namespace md
