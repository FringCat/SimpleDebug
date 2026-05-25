#!/usr/bin/env bash
# Build simple-debug_<version>_amd64.deb into dist/
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
VERSION="${VERSION:-0.1.0}"
PKG=simple-debug
ARCH="$(dpkg --print-architecture)"
OUT_NAME="${PKG}_${VERSION}_${ARCH}.deb"
BUILD="$ROOT/build-deb"
CMAKE_BUILD="$BUILD/cmake"
STAGE="$BUILD/stage"
DEBIAN="$STAGE/DEBIAN"

need() {
  for f in third_party/imgui/imgui.cpp third_party/implot/implot.cpp third_party/glfw/include/GLFW/glfw3.h; do
    if [[ ! -f "$ROOT/$f" ]]; then
      echo "缺少 $f — 请先运行 ./run.sh 或手动 clone third_party" >&2
      exit 1
    fi
  done
}

need

rm -rf "$BUILD"
mkdir -p "$STAGE" "$ROOT/dist"

echo "==> configure & build (Release)"
cmake -S "$ROOT" -B "$CMAKE_BUILD" -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX=/usr
cmake --build "$CMAKE_BUILD" -j"$(nproc)"

echo "==> install to staging"
DESTDIR="$STAGE" cmake --install "$CMAKE_BUILD"

echo "==> DEBIAN metadata"
mkdir -p "$DEBIAN"
sed "s/@VERSION@/$VERSION/" "$ROOT/packaging/DEBIAN/control" >"$DEBIAN/control"
install -m 755 "$ROOT/packaging/DEBIAN/postinst" "$DEBIAN/postinst"

echo "==> dpkg-deb"
dpkg-deb --root-owner-group --build "$STAGE" "$ROOT/dist/$OUT_NAME"

echo "==> done: $ROOT/dist/$OUT_NAME"
dpkg-deb -I "$ROOT/dist/$OUT_NAME"
echo
echo "安装: sudo apt install ./dist/$OUT_NAME"
