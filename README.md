# SimpleDebug

一款缝合了J-Flash（烧录） + JlinkRTT（打印） + J-Scope（波形）的调试软件。

## 作者碎碎念

事情的起因是鄙人最近换了新系统（windows -> ubuntu），编译项目的方式也换成了Cmake，调试平台本来打算从RTT+Jscope转成Ozone的，奈何鄙人智力低下迟迟上手不了，加上外语水平更是烂到了逆天的程度（除了会认几个C语言关键字以外完全文盲），无奈之下召唤cursor帮我把最喜欢的几个调试工具缝在了一起，集烧录波形打印于一体的缝合调试软件，美名曰"SimpleDebug"。

## 功能

| 模块               | 实现                                                                                                                        |
| ------------------ | --------------------------------------------------------------------------------------------------------------------------- |
| **Flash**    | 工程 `project.sdebug` + 动态 J-Link 脚本（擦除/校验/运行可配）；器件列表来自 J-Link `ExpDevList`（约 1.4 万颗，可搜索） |
| **RTT 终端** | `JLINK_RTTERMINAL_*`                                                                                                      |
| **Scope**    | **J-Link HSS** 读 RAM；按钮打开变量表（ELF 符号 + `motor.*`，偏移与固件同编译选项）；滚轮缩放、右键平移             |

波形使用 **16384 点环形缓冲 + ImPlot**，UI 线程 60 fps 刷新，避免 Python/Qt 卡顿。

## 依赖

```bash
sudo apt install build-essential cmake git pkg-config libgl1-mesa-dev fonts-noto-cjk zenity
# 编译 GLFW 时通常还需要 X11/Wayland 开发头文件（仅编译期，不链接系统 SDL）：
# sudo apt install libx11-dev libxrandr-dev libxi-dev libxinerama-dev libxcursor-dev \
#   libwayland-dev libxkbcommon-dev libdecor-0-dev
# SEGGER J-Link → /opt/SEGGER/JLink/libjlinkarm.so
```

### third_party 目录（本地源码，自行 clone）

| 路径                        | 仓库                                  | 分支                |
| --------------------------- | ------------------------------------- | ------------------- |
| `tool/third_party/glfw`   | https://github.com/glfw/glfw.git      | `3.4`             |
| `tool/third_party/imgui`  | https://github.com/ocornut/imgui.git  | `v1.91.6-docking` |
| `tool/third_party/implot` | https://github.com/epezent/implot.git | `v0.16`           |

`./run.sh` 会在缺失时自动 clone（需 GitHub）。

## Debian 安装包（.deb）

已提供 **amd64** 安装包，适合不想本地编译、直接安装使用的场景。

### 前置：SEGGER J-Link（必装，不含在 deb 内）

从 [SEGGER J-Link 下载页](https://www.segger.com/downloads/jlink/) 安装 Linux 版（常见路径 `/opt/SEGGER/JLink/`），需包含：

- `libjlinkarm.so`
- `JLinkExe`（建议在 `PATH` 中，例如 `export PATH=/opt/SEGGER/JLink:$PATH`）

### 安装

```bash
cd tool
sudo apt install ./dist/simple-debug_0.1.0_amd64.deb
# 或：sudo dpkg -i dist/simple-debug_0.1.0_amd64.deb && sudo apt -f install
```

依赖（`apt` 会自动拉取）：`libopengl0`、`zenity`（或 `kdialog`）；推荐 `fonts-noto-cjk` 显示中文。

安装后：

| 命令                     | 说明                                    |
| ------------------------ | --------------------------------------- |
| `simple_debug`         | 主程序（应用菜单**SimpleDebug**） |
| `hss_smoke_test <elf>` | 无头 HSS 自检                           |
| `readmem_probe`        | 读内存探测                              |

在**固件工程仓库根目录**（含 `debug/flash.jlink`）下启动 `simple_debug`，行为与源码运行一致；布局仍写在当前目录的 `simple_debug.ini`。

### 自行打 deb 包

```bash
cd tool
chmod +x packaging/build-deb.sh
./packaging/build-deb.sh          # 输出 dist/simple-debug_0.1.0_amd64.deb
VERSION=0.2.0 ./packaging/build-deb.sh   # 指定版本号
```

需已具备 `third_party/` 源码（见上表）；打包容器需已安装 README「依赖」中的编译与开发库。

## 构建与运行

```bash
cd tool
chmod +x run.sh
./run.sh
```

`./run.sh` 前台启动 GUI，**关闭窗口**后终端才返回。请在有图形桌面的终端运行。

或：

```bash
cmake -S tool -B tool/build -DCMAKE_BUILD_TYPE=Release
cmake --build tool/build -j$(nproc)
./tool/build/simple_debug
```

在任意嵌入式工程仓库根目录或 `tool/` 下运行均可（自动查找 `debug/flash.jlink`）。

### Windows（MSVC / Visual Studio 2022）

前置：

- Visual Studio 2022，勾选「使用 C++ 的桌面开发」（MSVC + Windows SDK）。
- CMake ≥ 3.20（VS 自带或独立安装均可）。
- `third_party/` 放仓库根目录（见上表；imgui 必须用 **`v1.91.6-docking`**，1.92+ 改了 `TabActive`/`TexDesiredWidth`，编译不过）。
- SEGGER J-Link 已安装（默认 `C:\Program Files\SEGGER\JLink`）。程序会自动在 `%ProgramFiles%\SEGGER\*` 下找 `JLink.exe` 和 `JLink_x64.dll`。

```bat
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release
build\Release\simple_debug.exe --root D:\path\to\your-firmware-repo
```

也可以直接双击 exe：它在 **当前目录及其上级**找仓库根（`scripts/elf_vars.py`、`debug/flash.jlink`、`third_party/imgui/imgui.cpp` 任一存在即可），找不到就退化成当前目录。

工程里没填 HEX/ELF 时，程序会去 `<root>/build` 下**递归找最新修改的 `.hex` / `.elf` 自动预填**（`--root` 指向固件仓库即可直接点"连接"）。想换固件版本就重新点"浏览"选，或者删掉工程文件里的 `hex=`/`elf=` 两行让它重新发现。

注意事项：

- 布局/INI 默认写在 `<仓库>/tool/simple_debug.ini`；仓库不可写时自动落到 `%APPDATA%\SimpleDebug\simple_debug.ini`。
- ELF 变量表已经完全内置解析（DWARF + 符号表），**Windows 上不需要 python**，也不需要 `arm-none-eabi-*` 工具链。解析器在真实固件上的回归结果见 [`docs/validation-dwarf.md`](docs/validation-dwarf.md)（VESC 固件 1904 个变量与 python 参考实现逐行一致）。
- 无头自检：`build\Release\hss_smoke_test.exe build\Release\x1.elf`，期望输出 `PASS`。
- `readmem_probe` 是 Linux 下的 dlopen 探针，Windows 不构建。

### 器件列表（类似 J-Flash）

首次使用在 **连接** / **烧录** 面板点击 **「从 J-Link 导入器件列表」**（需已安装 `JLinkExe`）。列表缓存于 `tool/.cache/jlink_devices.txt`，之后启动自动加载。在搜索框输入厂商或型号（如 `STM32G474`）后从下拉框选择；也可点 **刷新器件列表** 以匹配当前 J-Link 版本。

## 无头自检

在目标工程仓库根目录：

```bash
export LD_LIBRARY_PATH=/opt/SEGGER/JLink:$LD_LIBRARY_PATH
JLinkExe -nogui 1 -CommanderScript debug/flash.jlink
./tool/build/hss_smoke_test build/Release/x1.elf   # 期望输出 PASS
```

## 工程文件 `project.sdebug`

后缀 **`.sdebug`**，默认文件名 `project.sdebug`（放在仓库根目录）。保存器件、速度、hex/elf 路径及烧录选项。菜单 **工程 → 加载/保存**。

仍会自动读取旧版 `motorcore.motorproj`（若存在且尚无 `project.sdebug`）。

烧录选项：擦除、校验（`verifybin`）、复位运行；**仅下载** 预设会关闭上述三项。

## 流程

1. 编译固件
2. **工程** 确认 hex 路径 → **烧录** → **连接** → **启动监视**
3. **波形**：勾选通道、冻结、导出 CSV；**RTT**：过滤、清空、保存日志

## 语言

菜单 **语言** → 中文 / English

## 窗口布局（类 Ozone）

- 各模块为独立可停靠窗口：**连接**、**烧录**、**RTT**、**波形**
- 拖标题栏可停靠/拆分/合并；拖出主区域可浮动；支持折叠（最小化）与调整大小
- 布局自动保存到 `tool/simple_debug.ini`（或运行目录下的 `simple_debug.ini`）
- 菜单 **视图** 可显示/隐藏各窗口，**重置布局** 恢复默认分栏
## Windows 版说明（2026-11-28）

- 构建：`cmake -S . -B build -G "Visual Studio 17 2022" -A x64` + `cmake --build build --config Release`
- 默认 WIN32 子系统（无控制台窗口）；排错时加 `-DSD_CONSOLE=ON` 保留控制台
- 界面已重写：深/浅主题、中/英双语、卡片式面板、等宽日志（中文不乱码）
- 配置与缓存统一放 `%APPDATA%\SimpleDebug\`（布局 ini、`ui.cfg` 主题语言、器件缓存、临时烧录脚本）
- 详细说明与“无硬件自测结果”见 [docs/windows-ui-and-tests.md](docs/windows-ui-and-tests.md)
- 与 Ozone 的差距及补齐路线见 [docs/roadmap-ozone-parity.md](docs/roadmap-ozone-parity.md)
