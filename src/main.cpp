#include <GLFW/glfw3.h>

#include <cstdio>

#ifdef __APPLE__
#define GL_SILENCE_DEPRECATION
#endif
#include <GL/gl.h>

#include <imgui.h>
#include <imgui_impl_glfw.h>
#include <imgui_impl_opengl3.h>

#include "app.hpp"

int main(int, char**) {
  if (!glfwInit()) {
    std::fprintf(stderr, "glfwInit failed\n");
    return 1;
  }

  glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 3);
  glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 3);
  glfwWindowHint(GLFW_OPENGL_PROFILE, GLFW_OPENGL_CORE_PROFILE);
#ifdef __APPLE__
  glfwWindowHint(GLFW_OPENGL_FORWARD_COMPAT, GLFW_TRUE);
#endif
  glfwWindowHint(GLFW_SCALE_TO_MONITOR, GLFW_TRUE);

  GLFWwindow* window =
      glfwCreateWindow(1400, 900, "SimpleDebug", nullptr, nullptr);
  if (!window) {
    std::fprintf(stderr, "glfwCreateWindow failed\n");
    glfwTerminate();
    return 1;
  }
  glfwMakeContextCurrent(window);
  glfwSwapInterval(1);

  md::App app;
  if (!app.init(window)) {
    glfwDestroyWindow(window);
    glfwTerminate();
    return 1;
  }

  while (!glfwWindowShouldClose(window)) {
    glfwPollEvents();

    int fb_w = 0;
    int fb_h = 0;
    glfwGetFramebufferSize(window, &fb_w, &fb_h);
    if (fb_w > 0 && fb_h > 0) {
      glViewport(0, 0, fb_w, fb_h);
      float cr = 0.10f;
      float cg = 0.11f;
      float cb = 0.13f;
      app.framebuffer_clear_color(cr, cg, cb);
      glClearColor(cr, cg, cb, 1.0f);
      glClear(GL_COLOR_BUFFER_BIT);
    }

    app.frame();
    ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
    glfwSwapBuffers(window);
  }

  app.shutdown();
  glfwDestroyWindow(window);
  glfwTerminate();
  return 0;
}
