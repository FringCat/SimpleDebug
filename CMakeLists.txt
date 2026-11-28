cmake_minimum_required(VERSION 3.22)
project(simple_debug CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(MSVC)
  # 源码里有大量中文/UTF-8 字面量，不加 /utf-8 会被按 GBK 解析成乱码。
  # /wd4819：MSVC 对无 BOM 的 UTF-8 文件仍会报"当前代码页不能表示的字符"，
  # 实际解析已被 /utf-8 处理正确，这里关掉这条噪音（不关的话每个中文文件刷一遍）。
  add_compile_options(/utf-8 /W3 /permissive- /wd4819)
  add_compile_definitions(NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
else()
  add_compile_options(-Wall -Wextra -Wno-unused-parameter)
endif()

find_package(OpenGL REQUIRED)
find_package(Threads REQUIRED)

# --- GLFW：本地静态库，不链接系统 SDL ---
set(GLFW_DIR ${CMAKE_SOURCE_DIR}/third_party/glfw)
if(NOT EXISTS "${GLFW_DIR}/include/GLFW/glfw3.h")
  message(FATAL_ERROR
    "缺少 ${GLFW_DIR}。请执行:\n"
    "  git clone --depth 1 -b 3.4 https://github.com/glfw/glfw.git third_party/glfw")
endif()
set(GLFW_BUILD_DOCS OFF CACHE BOOL "" FORCE)
set(GLFW_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(GLFW_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(GLFW_INSTALL OFF CACHE BOOL "" FORCE)
add_subdirectory(${GLFW_DIR} ${CMAKE_BINARY_DIR}/glfw EXCLUDE_FROM_ALL)

# --- ImGui / ImPlot：本地 third_party ---
set(IMGUI_DIR ${CMAKE_SOURCE_DIR}/third_party/imgui)
set(IMPLOT_DIR ${CMAKE_SOURCE_DIR}/third_party/implot)
if(NOT EXISTS "${IMGUI_DIR}/imgui.cpp")
  message(FATAL_ERROR "缺少 ${IMGUI_DIR}")
endif()
if(NOT EXISTS "${IMPLOT_DIR}/implot.cpp")
  message(FATAL_ERROR "缺少 ${IMPLOT_DIR}")
endif()

set(IMGUI_SOURCES
  ${IMGUI_DIR}/imgui.cpp
  ${IMGUI_DIR}/imgui_draw.cpp
  ${IMGUI_DIR}/imgui_tables.cpp
  ${IMGUI_DIR}/imgui_widgets.cpp
  ${IMGUI_DIR}/backends/imgui_impl_glfw.cpp
  ${IMGUI_DIR}/backends/imgui_impl_opengl3.cpp
)

# 与平台无关的公共源文件（GUI 与命令行工具共用）。
set(SD_CORE_SOURCES
  src/platform.cpp
  src/elf_scope.cpp
  src/dwarf_vars.cpp
  src/scope_channel.cpp
  src/jlink_drv.cpp
  src/hss_sampler.cpp
  src/scope_ring.cpp
)

# 平台相关链接库集中处理：Windows 需要 opengl32 / comdlg32（文件对话框）/ shell32。
function(sd_link_platform target)
  target_link_libraries(${target} PRIVATE
    OpenGL::GL
    ${CMAKE_DL_LIBS}
    Threads::Threads
  )
  if(WIN32)
    target_link_libraries(${target} PRIVATE opengl32 user32 gdi32 shell32 comdlg32 version)
  endif()
  if(UNIX AND NOT APPLE)
    target_link_libraries(${target} PRIVATE m)
  endif()
endfunction()

# 选项：Windows 上是否保留控制台。默认 OFF —— GUI 程序双击时不弹黑框，
# 致命错误由 main.cpp 的 report_fatal() 弹 MessageBox。需要看 stdout 时
# 用 -DSD_CONSOLE=ON 重新配置。
option(SD_CONSOLE "Keep the console window on Windows builds" OFF)

if(WIN32 AND NOT SD_CONSOLE)
  add_executable(simple_debug WIN32
    src/main.cpp
    src/app.cpp
    src/i18n.cpp
    src/flash_runner.cpp
    src/project.cpp
    src/flash_script.cpp
  src/terminal.cpp
    src/file_dialog.cpp
    src/jlink_devices.cpp
    ${SD_CORE_SOURCES}
    ${IMGUI_SOURCES}
    ${IMPLOT_DIR}/implot.cpp
    ${IMPLOT_DIR}/implot_items.cpp
  )
else()
  add_executable(simple_debug
    src/main.cpp
    src/app.cpp
    src/i18n.cpp
    src/flash_runner.cpp
    src/project.cpp
    src/flash_script.cpp
  src/terminal.cpp
    src/file_dialog.cpp
    src/jlink_devices.cpp
    ${SD_CORE_SOURCES}
    ${IMGUI_SOURCES}
    ${IMPLOT_DIR}/implot.cpp
    ${IMPLOT_DIR}/implot_items.cpp
  )
endif()

# WIN32 子系统默认找 WinMain，但我们只有一个标准的 main()：
# MSVC 用 /ENTRY 指定 CRT 的 main 入口；MinGW 的 -mwindows 自带这个行为。
if(WIN32 AND NOT SD_CONSOLE AND MSVC)
  target_link_options(simple_debug PRIVATE /ENTRY:mainCRTStartup)
endif()

target_include_directories(simple_debug PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/src
  ${IMGUI_DIR}
  ${IMGUI_DIR}/backends
  ${IMPLOT_DIR}
)

target_compile_definitions(simple_debug PRIVATE
  IMGUI_IMPL_OPENGL_LOADER_GLFW
  GLFW_INCLUDE_NONE
)

target_link_libraries(simple_debug PRIVATE glfw)
sd_link_platform(simple_debug)

add_executable(hss_smoke_test
  src/hss_smoke_test.cpp
  ${SD_CORE_SOURCES}
)
target_include_directories(hss_smoke_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
sd_link_platform(hss_smoke_test)

# readmem_probe 是直接 dlopen 的 Linux 调试探针，Windows 上不构建。
if(UNIX)
  add_executable(readmem_probe src/readmem_probe.cpp)
  sd_link_platform(readmem_probe)
  set_target_properties(readmem_probe PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR})
endif()

set_target_properties(simple_debug PROPERTIES
  RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}
)
set_target_properties(hss_smoke_test PROPERTIES
  RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}
)

# J-Link 的 libjlinkarm 不在系统库路径里：Linux 上保留 rpath，Windows 上靠 PATH/DLL 查找。
if(UNIX)
  set_target_properties(simple_debug hss_smoke_test readmem_probe PROPERTIES
    BUILD_RPATH "/opt/SEGGER/JLink"
    INSTALL_RPATH "/opt/SEGGER/JLink")
endif()

# --- install (dpkg / cmake --install) ---
include(GNUInstallDirs)

if(WIN32)
  install(TARGETS simple_debug hss_smoke_test
    RUNTIME DESTINATION .)
else()
  install(TARGETS simple_debug hss_smoke_test readmem_probe
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
  # Python 参考脚本：C++ 版已内置 DWARF 解析，但脚本留作对照/离线工具，
  # 原 .deb 漏装 scripts/ 导致"ELF 变量表加载失败"，这里补上。
  install(DIRECTORY scripts/
    DESTINATION ${CMAKE_INSTALL_DATADIR}/simple-debug/scripts
    FILES_MATCHING PATTERN "*.py")
  if(EXISTS "${CMAKE_SOURCE_DIR}/packaging/simple-debug.desktop")
    install(FILES packaging/simple-debug.desktop
      DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)
  endif()
endif()
