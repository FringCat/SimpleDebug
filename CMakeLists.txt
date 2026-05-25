cmake_minimum_required(VERSION 3.22)
project(simple_debug CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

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

add_executable(simple_debug
  src/main.cpp
  src/app.cpp
  src/i18n.cpp
  src/jlink_drv.cpp
  src/hss_sampler.cpp
  src/scope_ring.cpp
  src/flash_runner.cpp
  src/project.cpp
  src/flash_script.cpp
  src/file_dialog.cpp
  src/jlink_devices.cpp
  src/elf_scope.cpp
  src/scope_channel.cpp
  ${IMGUI_SOURCES}
  ${IMPLOT_DIR}/implot.cpp
  ${IMPLOT_DIR}/implot_items.cpp
)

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

target_link_libraries(simple_debug PRIVATE
  glfw
  OpenGL::GL
  ${CMAKE_DL_LIBS}
  Threads::Threads
)

if(UNIX AND NOT APPLE)
  target_link_libraries(simple_debug PRIVATE m)
endif()

set_target_properties(simple_debug PROPERTIES
  RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}
  BUILD_RPATH "/opt/SEGGER/JLink"
)

add_executable(hss_smoke_test
  src/hss_smoke_test.cpp
  src/elf_scope.cpp
  src/scope_channel.cpp
  src/jlink_drv.cpp
  src/hss_sampler.cpp
  src/scope_ring.cpp
)
target_include_directories(hss_smoke_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(hss_smoke_test PRIVATE ${CMAKE_DL_LIBS} Threads::Threads)
if(UNIX AND NOT APPLE)
  target_link_libraries(hss_smoke_test PRIVATE m)
endif()
add_executable(readmem_probe src/readmem_probe.cpp)
set_target_properties(readmem_probe PROPERTIES BUILD_RPATH "/opt/SEGGER/JLink")

set_target_properties(hss_smoke_test PROPERTIES
  RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}
  BUILD_RPATH "/opt/SEGGER/JLink"
)

# --- install (dpkg / cmake --install) ---
include(GNUInstallDirs)

install(TARGETS simple_debug hss_smoke_test readmem_probe
  RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})

if(EXISTS "${CMAKE_SOURCE_DIR}/packaging/simple-debug.desktop")
  install(FILES packaging/simple-debug.desktop
    DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)
endif()
