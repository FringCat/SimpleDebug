#!/usr/bin/env bash
set -euo pipefail
ROOT="$(cd "$(dirname "$0")" && pwd)"
cd "$ROOT"

BUILD_DIR="$ROOT/build"
EXE="$BUILD_DIR/simple_debug"

clone_dep() {
  local dir=$1 url=$2 branch=$3
  if [[ ! -d "$ROOT/$dir" ]]; then
    echo "==> clone $dir"
    git clone --depth 1 --branch "$branch" "$url" "$ROOT/$dir"
  fi
}

need_deps=0
for f in third_party/imgui/imgui.cpp third_party/implot/implot.cpp third_party/glfw/include/GLFW/glfw3.h; do
  [[ -f "$ROOT/$f" ]] || need_deps=1
done

if [[ $need_deps -eq 1 ]]; then
  echo "==> 下载 UI 依赖到 third_party/（仅首次，需 GitHub）"
  mkdir -p "$ROOT/third_party"
  clone_dep third_party/imgui https://github.com/ocornut/imgui.git v1.91.6-docking
  clone_dep third_party/implot https://github.com/epezent/implot.git v0.16
  clone_dep third_party/glfw https://github.com/glfw/glfw.git 3.4
fi

if [[ ! -f "$BUILD_DIR/CMakeCache.txt" ]] || [[ ! -x "$EXE" ]]; then
  echo "==> 配置并编译 SimpleDebug（GLFW 静态库 + OpenGL3，不用系统 SDL）"
  cmake -S . -B "$BUILD_DIR" -DCMAKE_BUILD_TYPE=Release
  cmake --build "$BUILD_DIR" -j"$(nproc)"
fi

if [[ -z "${DISPLAY:-}" && -z "${WAYLAND_DISPLAY:-}" ]]; then
  echo "警告: 未设置 DISPLAY / WAYLAND_DISPLAY（请在本机桌面终端运行）" >&2
fi

export LD_LIBRARY_PATH="/opt/SEGGER/JLink:${LD_LIBRARY_PATH:-}"
echo "==> 启动 GUI: $EXE"
echo "    （GLFW + OpenGL3；关闭窗口后终端返回）"
exec "$EXE" "$@"
