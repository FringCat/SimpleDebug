#include "app.hpp"

// Windows 上 GL/gl.h 依赖 windows.h 先定义 APIENTRY/WINGDIAPI，所以必须先包含。
// 目标里定义了 GLFW_INCLUDE_NONE，glfw3.h 不会再帮我们带 GL 头，这里显式包含。
#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <GL/gl.h>
#elif defined(__APPLE__)
#include <OpenGL/gl3.h>
#else
#include <GL/gl.h>
#endif
#if defined(_WIN32)
#define GLFW_EXPOSE_NATIVE_WIN32
#endif
#include <GLFW/glfw3.h>
#if defined(_WIN32)
#include <GLFW/glfw3native.h>
#include <dwmapi.h>
#pragma comment(lib, "dwmapi.lib")
#endif

#include <imgui.h>
#include <imgui_impl_glfw.h>
#include <imgui_impl_opengl3.h>

#include <cstdio>
#include <filesystem>
#include <exception>
#include <string>

#include "platform.hpp"

namespace {

// 致命错误统一出口：GUI 版是 WIN32 子系统程序，没有控制台可看，
// 所以 Windows 上额外弹一个 MessageBox，双击启动失败时用户不至于一脸茫然。
void report_fatal(const char* message) {
  std::fprintf(stderr, "%s\n", message);
  std::fflush(stderr);
#if defined(_WIN32)
  ::MessageBoxA(nullptr, message, "SimpleDebug", MB_OK | MB_ICONERROR);
#endif
}

// 让 Windows 的系统标题栏跟着深色主题走（Win10 1809+）。失败无所谓，只是不好看。
void apply_dark_titlebar(GLFWwindow* window) {
#if defined(_WIN32) && defined(GLFW_EXPOSE_NATIVE_WIN32)
  HWND hwnd = glfwGetWin32Window(window);
  if (hwnd == nullptr) {
    return;
  }
  const BOOL dark = TRUE;
  // 20 = DWMWA_USE_IMMERSIVE_DARK_MODE（旧版 SDK 头里没有这个枚举，直接传值）。
  const HRESULT hr =
      DwmSetWindowAttribute(hwnd, 20, &dark, sizeof(dark));
  if (FAILED(hr)) {
    DwmSetWindowAttribute(hwnd, 19, &dark, sizeof(dark));  // Win10 1809 的旧编号
  }
  // 顺便把边框颜色压到和界面一致，避免白边。
  const COLORREF border = RGB(26, 28, 34);
  DwmSetWindowAttribute(hwnd, 34, &border, sizeof(border));  // DWMWA_BORDER_COLOR
#else
  (void)window;
#endif
}

void glfw_error_callback(int code, const char* desc) {
  std::fprintf(stderr, "[glfw] error %d: %s\n", code, desc != nullptr ? desc : "?");
}

void print_usage(const char* argv0) {
  std::printf(
      "SimpleDebug - J-Link flash + RTT + scope front end\n"
      "\n"
      "usage: %s [--root <repo-dir>]\n"
      "\n"
      "  --root <dir>  仓库根目录（含 scripts/elf_vars.py 或 third_party/）\n"
      "                不指定时按 当前目录 -> 可执行文件目录 向上自动探测\n",
      argv0 != nullptr ? argv0 : "simple_debug");
}

bool parse_args(int argc, char** argv, std::filesystem::path& root, bool& want_help) {
  for (int i = 1; i < argc; ++i) {
    const std::string arg = argv[i] != nullptr ? argv[i] : "";
    if (arg == "--root") {
      if (i + 1 >= argc) {
        std::fprintf(stderr, "--root 需要一个目录参数\n");
        return false;
      }
      root = std::filesystem::path(argv[++i]);
      continue;
    }
    if (arg == "-h" || arg == "--help") {
      want_help = true;
      continue;
    }
    // 桌面环境可能塞进来的参数（--display 之类）直接忽略，别让它挡住启动。
    std::fprintf(stderr, "忽略未知参数: %s\n", arg.c_str());
  }
  return true;
}

int run_app(int argc, char** argv) {
  std::filesystem::path root;
  bool want_help = false;
  if (!parse_args(argc, argv, root, want_help)) {
    return 2;
  }
  if (want_help) {
    print_usage(argc > 0 ? argv[0] : nullptr);
    return 0;
  }

  glfwSetErrorCallback(glfw_error_callback);
  if (glfwInit() == 0) {
    report_fatal("glfwInit 失败：无法初始化 GLFW/Win32 窗口系统");
  }

  glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 3);
  glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 3);
  glfwWindowHint(GLFW_OPENGL_PROFILE, GLFW_OPENGL_CORE_PROFILE);
#ifdef __APPLE__
  glfwWindowHint(GLFW_OPENGL_FORWARD_COMPAT, GLFW_TRUE);
#endif
  glfwWindowHint(GLFW_SCALE_TO_MONITOR, GLFW_TRUE);
#ifdef _WIN32
  glfwWindowHint(GLFW_SCALE_FRAMEBUFFER, GLFW_TRUE);
#endif

  GLFWwindow* window = glfwCreateWindow(1400, 900, "SimpleDebug", nullptr, nullptr);
  if (window == nullptr) {
    report_fatal("创建窗口失败：请确认显卡驱动支持 OpenGL 3.3（远程桌面/虚拟机里常见）");
    glfwTerminate();
    return 1;
  }
  glfwSetWindowSizeLimits(window, 900, 600, GLFW_DONT_CARE, GLFW_DONT_CARE);
  // 直接以最大化启动：ImGui 的停靠节点在大幅放大窗口时不会按比例重排（中央节点吃掉
  // 全部新增空间），先按小窗口建布局再最大化会得到"左侧窄条、底部矮条"的怪比例。
  glfwMaximizeWindow(window);
  apply_dark_titlebar(window);

  glfwMakeContextCurrent(window);
  glfwSwapInterval(1);

  md::App app;
  if (!root.empty()) {
    app.set_root_hint(root);
  }
  if (!app.init(window)) {
    glfwDestroyWindow(window);
    glfwTerminate();
    return 1;
  }

  float r = 0.10f;
  float g = 0.10f;
  float b = 0.11f;
  app.framebuffer_clear_color(r, g, b);

  while (glfwWindowShouldClose(window) == 0) {
    glfwPollEvents();
    int fb_w = 0;
    int fb_h = 0;
    glfwGetFramebufferSize(window, &fb_w, &fb_h);
    if (fb_w > 0 && fb_h > 0) {
      glViewport(0, 0, fb_w, fb_h);
      glClearColor(r, g, b, 1.0f);
      glClear(GL_COLOR_BUFFER_BIT);
      app.frame();
      ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
      glfwSwapBuffers(window);
    } else {
      // 最小化时不要空转，等一会儿再看。
      md::sleep_ms(50);
    }
  }

  app.shutdown();
  glfwDestroyWindow(window);
  glfwTerminate();
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  md::set_program_path(argc > 0 ? argv[0] : nullptr);
  try {
    return run_app(argc, argv);
  } catch (const std::exception& e) {
    report_fatal(e.what());
    return 1;
  } catch (...) {
    report_fatal("SimpleDebug 异常退出（未知异常）");
    return 1;
  }
}
