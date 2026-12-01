# Windows 版界面重写 与 无硬件自测记录

本文记录 SimpleDebug 在 Windows 上的界面重写（2026-11-28）以及在没有 J-Link / 目标板的情况下
用屏幕级自动化（Windows Computer Use）跑出来的功能自测结果。

## 1. 界面重写

### 设计系统

- 调色板集中在 `src/app.cpp` 的 `Palette` / `palette_for()`：深色 `bg #0E1013`、卡片 `#15181D`、
  浮起 `#1E222A`、强调色 `#4C8DFF`；浅色为对应的一套浅灰白。
- 全局**边框宽度归零**，层级靠底色区分：窗口/停靠区用 `bg`，卡片用 `surface`，输入框用 `raised`。
- 圆角统一：窗口 10、卡片 10、输入框 6、标签页 7；间距 10/8。
- 新增小部件（`src/app.cpp` 匿名命名空间）：`section_header()`、`kv_row()`（键灰、值右对齐、
  过长从左截断并带 hover 全文）、`status_pill()`（圆角胶囊+圆点）、`primary_button()`、
  `danger_button()`、`begin_card()/end_card()`、`text_muted()`。
- 字体：正文 `msyh.ttc`（含中文），标题 `g_font_title`（1.2×），日志/终端 `g_font_mono`
  （Consolas + 合并界面字体，**保证中文日志不出现 `?`**）。

### 面板

| 面板 | 组成 |
| --- | --- |
| 连接 | 状态徽章 → 目标卡片（器件/速度/连接）→ 会话控制（断开/启动监视/烧录）→ 会话信息（kv 行）→ 操作日志（等宽、虚拟化、自动滚底） |
| 烧录 | 工程卡片 → 固件（HEX/ELF + 浏览）→ 烧录选项 → 开始烧录 → 日志（占剩余高度） |
| 波形 | 绘图卡片 → 冻结/自动跟随 → 工具条（选择变量/重置视图/导出 CSV，**按宽度自动换行**）→ 状态胶囊 → 变量表 |
| RTT | 标题栏 + 清空/保存 → 等宽输出区（虚拟化）→ 过滤 + 发送 |

菜单栏右侧常驻 `器件 · 状态`。视图菜单可显隐四个面板，**重置布局** 会同时恢复被隐藏的面板。

### 持久化文件

- `%APPDATA%\SimpleDebug\simple_debug_v2.ini`：ImGui 停靠布局 / 窗口位置（改名是为了丢弃旧版
  那个“左侧窄条、底部矮条”的比例；老的 `simple_debug.ini` 不再读取）。
- `%APPDATA%\SimpleDebug\ui.cfg`：主题（`theme=dark|light`）与语言（`lang=zh|en`）。
- `%APPDATA%\SimpleDebug\jlink_devices.txt`、`export_devices.jlink`：器件列表缓存。
- `%APPDATA%\SimpleDebug\.generated_flash.jlink`：临时烧录脚本。
- `<--root 指向的工程>\project.sdebug`：工程配置（用户点“保存工程”时才写）。

> 这些文件以前会散落在被调试的固件仓库里，现在统一进 `config_dir()`；仓库里只在用户主动保存工程时出现
> `project.sdebug`。

## 2. Windows 构建

```powershell
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release
```

- 默认 **WIN32 子系统**（不弹控制台），入口用 `/ENTRY:mainCRTStartup`。
- 需要控制台输出（排错）时加 `-DSD_CONSOLE=ON`。
- 致命错误（GLFW 初始化失败等）会弹 `MessageBox` 而不是静默退出。
- 启动即最大化（`glfwMaximizeWindow`）：ImGui 的停靠节点在大幅放大窗口时不会按比例重排，
  先按小窗口建布局再最大化会得到“左侧窄条”的怪比例。

## 3. 无硬件自测结果

测试环境：Windows + MSVC Release 构建，`--root` 指向一个真实固件工程（VESC `bldc`，自带
`build/60_mk6/60_mk6.elf`），**不接 J-Link、不接目标板**，用屏幕级自动化逐个点击。

| # | 功能 | 结果 | 备注 |
| --- | --- | --- | --- |
| 1 | 启动 / 布局恢复 | ✅ | 首次启动生成默认停靠布局，之后从 ini 恢复 |
| 2 | 主题切换（深/浅） | ✅ | 立即生效并持久化，重启保持 |
| 3 | 语言切换（中/英） | ✅ | **停靠布局不丢失**（窗口 ID 用 `###` 固定） |
| 4 | 视图菜单显隐面板 | ✅ | 隐藏时不触发 ImGui 断言 |
| 5 | 重置布局 | ✅ | 恢复四个面板到默认位置并重新显示 |
| 6 | --root 自动发现 ELF | ✅ | 自动填入 `build/60_mk6/60_mk6.elf` |
| 7 | 浏览 ELF/HEX | ✅ | Win32 原生对话框，起始目录=当前文件所在目录 |
| 8 | 从 J-Link 导入器件列表 | ✅ | 实调 `JLink.exe`，13137 个器件，缓存进 `%APPDATA%` |
| 9 | 保存工程 | ✅ | 写出 `project.sdebug`，日志有中文提示 |
| 10 | 烧录（无探针） | ✅ | J-Link 报 `Cannot connect`，界面给“烧录失败（J-Link 报告错误，退出码 0）”，状态回空闲 |
| 11 | 连接（无探针） | ✅ | **后台线程**：点连接立刻显示「连接中…」且界面不卡；SEGGER 探针框关掉后回到`未连接`并写中文诊断 |
| 12 | ELF 变量表解析 | ✅ | VESC ELF 解析出 1904 个可绘图变量，与 python 脚本逐行一致 |
| 13 | 保存/导出日志 | ✅ | `另存为` 对话框，默认名 `simple_debug_rtt.log`；空日志时提示「没有可保存的内容」 |
| 14 | 导出 CSV | ✅ | `另存为` 对话框，默认名 `simple_debug_scope.csv`；无数据时提示「还没有采集到数据」 |
| 15 | 烧录取不到固件 | ✅ | 提示「还没有选择固件文件：请在上面的「固件 HEX」一行点「浏览」…」 |
| 16 | 速度步进 | ✅ | `+/-` 按 100（`Ctrl` 1 kHz 级）步进，输入框可直接改 |
| 17 | 器件下拉 | ✅ | 1.4 万条在弹窗内搜索（输入即过滤），选中即关闭 |
| 18 | 选择变量 | ✅ | 标题「选择变量」；ELF 无效时只报一次，并给「选择 ELF 文件」按钮 |

## 4. 已知限制 / 待办

0. 本轮自测另外抓到并已修掉的两个缺陷（记录在此，避免回归）：
   - 固件路径不存在时 `start_flash_job()` 直接 `return`，但调用方已经把 `state_` 置成
     `Flashing`，界面会**永久卡在“烧录中”**。现在失败分支会恢复 `state_ = Disconnected`。
   - 同一条失败路径的提示原是英文 `hex not found:`，现改为 `找不到固件文件: <路径>`。

1. ~~**连接调用在 UI 线程**~~ 已修：连接/器件导入统一走 `Impl::start_worker()` 后台线程，
   界面显示「连接中…」并保持可操作；探针被占用时给出可读诊断。
2. **没有硬件断点/单步/寄存器/反汇编**——见 `docs/roadmap-ozone-parity.md`，
   做到 M2（源码级断点 + 调用栈）才算“初步替代 Ozone”。
3. 波形/RTT 的真实数据链路（`HSS`、RTT 读）必须接硬件才能验证，本次未覆盖。
4. 主题/语言之外的用户偏好（例如上次选中的工程、窗口尺寸）暂未持久化。

## 5. 操作便利性修复（第二轮，2026-11-28）

上一轮界面重写后，用屏幕级自动化把所有按钮/菜单点了一遍，按“哪些地方让人手忙脚乱”排出来并逐条修掉：

| 问题 | 修法 |
| --- | --- |
| 「选择变量」开着就每帧重解析 ELF、操作日志被 `ELF 文件路径: …` 刷屏 | 只在打开弹窗那一刻解析一次（`scope_symbols_tried_`）；失败只记一条 |
| 弹窗标题显示内部 ID `scope_var_modal` | `BeginPopupModal(tr("scope_pick_title"))`，标题串带 `###scope_var_modal` 固定 ID |
| 速度 `+/-` 每次只动 1 kHz（4 MHz→8 MHz 要点 4000 次） | `labeled_input_int(..., step=100, fast_step=1000)`，按钮加大、带 tooltip |
| 器件下拉 1.4 万条只有 ~7 行、搜索框在弹窗外、型号被截断 | 搜索框移进弹窗（`IsWindowAppearing()` 自动聚焦），`HeightLarge`，选中即关 |
| 连接/烧录两个面板各有一套器件+速度 | 烧录面板改为只读 `kv_row` + 一句“在连接面板里改，两边同步” |
| RTT 底部「过滤/发送」被窗口底边裁掉 | 输出区高度由 `footer_top` 反推，footer 永远贴面板底部 |
| 「浏览」起点落在程序自己的 `build\Release`、标题还是英文 | 默认目录=当前文件所在目录（否则 `<--root>/build`），标题走 `tr()` |
| CSV/日志静默覆盖到工程根目录 | 改成 `另存为` 对话框（`save_text_file_dialog()`），默认名与过滤器都带 i18n |
| 空固件路径报「找不到固件文件: 」后面空白 | 改为「还没有选择固件文件：请点「浏览」…」 |
| 无探针时界面卡 8~26 秒、状态还写「未连接」 | 后台线程 + 「连接中…」状态 + 可读的失败诊断 |
| 错误文案中英混杂 | `jlink_drv` 的连接失败、`flash_script` 的固件缺失都改成中文整句 |
| 输入框在浅色主题下看不出边界 | `FrameBorderSize = 1`、`FrameBg` 浅色用浅灰、`DisabledAlpha = 0.72` |
| 会话卡片里 HEX/ELF 长路径溢出卡片右边 | `kv_row` 的值区域宽度按可用宽度扣除标签宽度 |
| 默认布局左侧过窄、底部过矮 | 停靠 ini 改名 + 显式 `DockBuilderSetNodeSize` + 启动即最大化 |

回归方式：`cmake --build build --config Release` 必须 0 error 0 warning；然后
`build\Release\simple_debug.exe --root <工程>` 手动过一遍上表 18 项。

## 6. 视觉评审后的第三轮（2026-11-28）

用 UI/UX 设计库（`design_review` + `design_search`）对深色/浅色两套界面做了评审，
按“操作便利”排序后全部落地（P0 3 条 / P1 3 条 / P2 4 条）。

### 6.1 令牌

| 类别 | 深色 | 浅色 |
| --- | --- | --- |
| 画布 `bg` | `#0F1217` | `#E8EBF0` |
| 卡片 `surface` | `#171C23` | `#FFFFFF` |
| 浮起 `raised` | `#232A34` | `#F2F5F9` |
| 边框 `border` | `#323A45` | `#D4D9E1` |
| 正文 / 次要 | `#E7EBF1` / `#959EA9` | `#1B2028` / `#5C6673` |
| 强调（选择）`accent` | `#4C8DFF` | `#256FC0` |
| 执行 `action` | `#22C55E`（表面字 `#08140D`） | `#16A34A` |
| 危险 `danger` | `#EF4444` | `#DC2626` |

- **语义三色**：绿=会让设备动作（连接/烧录/发送），中性浮起=选择类（浏览/复制/重载），红=破坏性（清空）。
- 深色主按钮由「白字 on `#4C8DFF`」（对比度 3.2:1，不达 AA）改为「深字 on `#22C55E`」（≥7:1）。
- 卡片恢复 1px 边框（`ChildBorderSize = 1`）；密度收紧：`WindowPadding(12,10)`、`FramePadding(9,6)`、
  `ItemSpacing(8,6)`、`CellPadding(8,4)`、`ScrollbarSize 13`；新增辅助字号 `g_font_small`（0.86×，`text_small()`）。

### 6.2 组件

- **图标**：不引图标字体，用 `ImDrawList` 画 `Icon { Plug, Bolt, Folder, Refresh, Send, Trash, Copy,
  Download, Save, Chart, Wave, Search, Info, Play, Stop, X }`，笔画 `max(1.3, size*0.10)`。
- **按钮族**：`primary_button` / `secondary_button` / `danger_button` → `draw_button()` 自绘
  （圆角底 + 悬停/按下态 + 图标与文字成组居中）；标签以 `##` 开头即为纯图标按钮（tooltip 补文案）。
- **空状态**：`empty_hint(icon, 标题, 副标题, 可选动作)`；波形、操作日志、RTT 三个面板在无数据时
  显示“缺什么 + 下一步点哪里”，不再只画一条 0..1 的空坐标轴。
- **长路径**：`elide_path()` 按目录段从尾往前保留（`…\build\60_mk6\60_mk6.hex`），不再从词中间截断。

### 6.3 布局

- 烧录面板改为「上方可滚动内容 + 底部固定动作条」：**开始烧录永远在首屏可见**。
- 日志/RTT 标题行的图标按钮用 `SameLine(GetWindowContentRegionMax().x - 总宽)` 右对齐。
- 操作日志把本程序事件（`[hh:mm:ss]` 开头）与 J-Link 命令行回显分开渲染（回显压暗一档）。
- 「选择变量」弹窗：自绘标题行 + 右上角关闭；尺寸用“透明宽度占位符”顶开 AutoFit
  （`Dummy(612,0)`），否则 AutoFit 与子窗口宽度互锁，窗口永远停在 ~350px。

回归方式同上；另外深/浅两套各截一张图对比（`.smoke/ui-dark-v2.jpg`、`.smoke/ui-light-v2.jpg`）。

---

## 7. 停靠与拖拽（2026-11-28 拖拽实测后修复）

一次全类型拖拽测试（停靠分隔条 / 标签拖出 / 浮动窗口移动与缩放 / 重新停靠 / 面板内分隔条）
暴露了三个问题，已修：

### 7.1 拖空的停靠区不再留黑洞

把某个节点里唯一的面板拖成浮动窗口后，ImGui **不会**回收空的中央节点，那块区域会一直空着
（实测占满窗口右侧 60%）。现在 `App::draw_empty_dock_hints()` 每帧遍历 dockspace 的叶子节点，
给"没有任何面板"的节点挂一个提示窗口：

- 标签名 `空区域 / Empty area`，锚点 `###dock_hint_<node-id>`（同一节点复用同一个窗口）；
- 内容是「把任意面板的标签拖到这里，或点下面的按钮恢复默认布局」+ **恢复默认布局** 按钮；
- 一旦有真实面板停靠进去，提示窗口本帧不再提交，标签自动消失。

### 7.2 浮动窗口被夹回工作区

从标签拖出的浮动窗口按"鼠标落点 + 上次尺寸"摆放，很容易大半落到屏幕外。`begin_panel()` 里
对 `DockId == 0` 的窗口每帧做一次夹取：最小 340×240、右下不超出 `GetMainViewport()->WorkRect`、
左上不越界。只有真的越界时才 `SetWindowPos/Size`，所以不会干扰正常拖动。

### 7.3 分隔条看得见、失效有解释

- 停靠分隔条 `DockingSeparatorSize` 3 → **5** px（3px 时实测要试 5~10 次才点中）。
- 停靠分隔条的 hover 颜色由 imgui 内部强制换成 `ImGuiCol_ResizeGripHovered/Active`
  （`imgui.cpp` 根节点 `PushStyleColor`），所以调的是这两项：hover 0.35→**0.80**，active→**实色 accent**。
- 波形面板内部的绘图区/表格分隔条：`kHSplitterH` 5 → **7** px，并且自己画一条 1px 分隔线
  （hover 时加粗成 accent 实线）；面板太矮、拖不动时把光标置为 `NotAllowed` 并提示
  「面板太矮，先把这个面板拉高再调整分隔条」。

验证：把 `波形` 标签拖出 → 右上角出现「空区域」提示 → 点「恢复默认布局」→ 四个面板回到默认位置
且浮动窗口被重新停靠（操作日志记一行「重置布局」）；把鼠标移到任一停靠分隔条上会整条变蓝。

### 7.4 选择变量弹窗：拖大不再留空白

弹窗原来是 AutoFit（内容定尺寸）+ 固定 300px 的列表，用户拖右下角放大时，列表不动、
按钮留在中间，下面就是一大片空白（实测窗口拉到 545×442，内容只占 350×215）。
另外它曾经为了顶开 AutoFit 用过 `Dummy(612,0)` 占位符。

现在改成：

- `SetNextWindowSize(660,480, Appearing)` 给固定初始尺寸，**不再用 AutoFit**；
  内容高度依赖"可用高度"、AutoFit 又依赖内容，两者互锁过一次（会缩成 30px 竖条）。
- 列表高度 = `GetContentRegionAvail().y - 按钮行高度`，下限 160px；拖大窗口 = 列表变长。
- 按钮紧跟列表（自然流式），不再用 `SetCursorPosY(GetWindowHeight() - …)` 硬贴底
  ——那会在首帧窗口还没尺寸时把内容挤成一条。
- 表格去掉 `ImGuiTableFlags_Resizable`：三列（名称/地址/大小）内容固定，能拖只会把
  某一列拉成空白，对选变量没帮助。
- ELF 路径那行加 `PushTextWrapPos(0)`，长路径自动换行而不是把窗口顶出横向滚动条。

## 7.5 隐藏问题第二轮（窗口变矮 / 面板变窄 / 状态为空）

这一轮不是"看着不顺手"，而是"某些尺寸/状态下根本用不了"。共同特征：布局用固定像素
写死，一旦可用空间小于它，控件被推到面板外面，既点不到也看不见。

| # | 症状 | 根因 | 修法 |
|---|------|------|------|
| 1 | 窗口压矮后「连接」面板的「会话」卡片被裁掉，且无法滚动 | 面板内容顺序绘制，没有滚动子窗口 | 上半部分装进 `conn_scroll` 子窗口（高度 = 可用高 − 日志最小高），日志固定在底部 |
| 2 | 波形面板右侧变量表拖动列边界 → 内容挤一边、留一片空白 | `ImGuiTableFlags_Resizable` | 去掉 `Resizable`（与选择变量弹窗一致），列宽由内容决定 |
| 3 | 空状态副标题比面板宽时，左边几个字被裁掉 | 居中用了 `(avail.x - text_w) * 0.5`，结果为负 | 先 `CalcTextSize(..., wrap_w)` 再 `max(0, ...)`，并 `PushTextWrapPos` 自动换行 |
| 4 | 烧录面板压矮时「开始烧录」被顶到面板外面 | `content_h = max(120, avail.y - bar_h)` 的 120 硬下限 | 下限降到 60，底部动作条优先保证可见 |
| 5 | RTT 面板压矮时过滤/发送行画到面板下边界之外 | `footer_top = max(body_top+28, ...)` 在空间不足时仍画 footer | 放不下就不画 footer（日志占满），并在光标处给出提示 |
| 6 | 波形底部竖直分隔条完全透明，用户不知道能拖 | 透明 `Button` 无任何视觉 | 改成 `InvisibleButton` + 自绘 1px 竖线，悬停加粗变 accent（与水平分隔条一致） |

检查方法（可复用）：把窗口缩到 `glfwSetWindowSizeLimits` 允许的最小尺寸（900×600 逻辑，
本机 DPI 187.5% 对应 1688×1125 物理），逐个面板看底部控件是否还在；再逐个把面板拖窄
到 150~250px 看按钮是否溢出；最后逐个清空数据（无 ELF / 无通道 / 无日志）看空状态。

## 8. RTT 面板（2026-11-29）

### 8.1 做了什么

| 能力 | 实现 |
| --- | --- |
| 通道自动发现 | 连上后扫 RAM（默认窗口 `0x20000000..0x20040000`，1KB 粒度）找 `"SEGGER RTT"` 魔数，解析 `SEGGER_RTT_CB` 的 `aUp`/`aDown` 描述符，拿到通道号、名字、上下行缓冲大小 |
| 多通道接收 | monitor 线程按启用的通道位掩码逐通道 `rtt_read`，按通道分缓存；UI 只勾选关心的通道 |
| 混合显示 | 勾了 2 个以上通道时给每行加 `[chN]` 前缀；只勾一个就不加（大多数固件只有一个 printf 通道） |
| 行首时间戳 | 可选，格式 `[HH:MM:SS.mmm]`，在 *合并时* 打，暂停恢复后也不会错位 |
| 十六进制 | 可选，按 16 字节一行转储，方便看协议包里的字段边界 |
| 暂停刷新 | 暂停只停 UI 合并，后台照收不误，恢复后一次补齐 |
| 发送通道 | 多通道时可选发给哪个 `aDown` 通道（默认 0） |
| 重新扫描 | 选项菜单里手动触发（连上后自动扫过一次） |

### 8.2 没有硬件怎么验证

设环境变量 `SIMPLEDEBUG_FAKE_RTT=1` 启动，`jlink_drv` 会切换成内置假数据源：

- `rtt_scan_channels()` 返回两个通道 `0 Terminal(1024B up)` / `1 Telemetry(512B up)`；
- `rtt_read()` 每 200ms 给每个通道吐一行（0 号像 `tick=12 vbus=24.1 rpm=1200`，1 号像 `ch1 pkt 12: 01 A5 3C 42`）；
- `App::init()` 顺手把状态设成"已连接"并启动 monitor 线程，面板立刻有数据。

```powershell
$env:SIMPLEDEBUG_FAKE_RTT = "1"
.\build\Release\simple_debug.exe --root <工程目录>
```

正式调试硬件时不要设这个变量；`rtt_read/rtt_scan_channels` 里都是先判 `fake_rtt_enabled()` 再走真实路径，二者互不影响。

### 8.3 实机验证清单（有探针时）

1. 连接 → 日志出现 `发现 N 个 RTT 通道`；面板出现 `接收通道` 行与对应复选框。
2. 只勾一个通道时没有 `[chN]` 前缀；勾两个以上时出现。
3. 选项里开「行首加时间戳」→ 新行带 `[HH:MM:SS.mmm]`；开「按十六进制显示」→ 变成 16 字节一行。
4. 开「暂停刷新」→ 面板停住，底部 `ok/drop` 计数继续涨；关掉后补齐。
5. 多通道时 `发送通道` 选 1，发一段文本，固件端应只在 1 号 aDown 收到。
6. 断开重连后再扫一次（选项 → 重新扫描通道）不崩、通道列表刷新。
## 9. 内嵌终端（2026-11-29）

### 9.1 做了什么

- 新增 `src/terminal.{hpp,cpp}`：`TerminalSession` 用管道把 `cmd.exe /Q /K chcp 65001 >nul`
  或 `powershell.exe -NoLogo -NoExit` 接进来，reader 线程把 stdout/stderr 收成行，
  顺便剥掉 ANSI 转义与 `\r`（`sanitize_terminal_line()`）。
- 新面板「终端」默认和 RTT 叠成一个 tab（两者都是"看输出 + 敲东西"）。
  第一次显示自动起 shell；右上角三个图标按钮 = 清空 / 复制全部 / 重启。
- 回车发送、发完自动把焦点留在输入框；输出区等宽字体 + `ImGuiListClipper` 虚拟化 + 贴底滚动。
- 停靠 ini 从 `simple_debug_v2.ini` 升到 `simple_debug_v3.ini`，让新布局（含终端 tab）重建一次。

### 9.2 已知限制

| 现象 | 原因 | 规避 |
| --- | --- | --- |
| 往 **cmd** 里输入中文会出现 `More?` 或乱码 | cmd 的管道 stdin 按本地 OEM 代码页解析，`chcp 65001` 只影响输出；UTF-8 与 OEM 两种编码在实测里都不稳 | 用 PowerShell（`[Console]::InputEncoding=UTF8` 已在启动参数里设好），或只敲 ASCII |
| 上行键不回溯历史 | 管道模式没有控制台的行编辑 | 需要的话后续做本地历史（`term_input_` 环形缓冲 + ↑↓ 回调） |
| `cls` / `clear` 不清屏 | 清屏靠 ANSI/控制台 API，管道里收不到 | 用面板右上角的清空按钮 |

### 9.3 自测记录

- `ver` → 回显 `> ver`（强调色）+ `Microsoft Windows [Version 10.0.26200.9974]`。
- 切换 shell（combo）会重启会话并把工作目录设成 `--root` 指定的工程目录。
- 输入框回车后焦点保持，可连续敲命令。
## 10. 实机验证（野火 STM32H750XB / J-Link V9）

### 10.1 台架固件
`D:\A-Work\AAA_projects\H750_bench`（独立小工程，gcc 12.2.1）：`linker.ld` + `startup.c` +
`rtt_min.c` + `main.c`。SysTick 1 kHz 更新 `g_sine/g_cos/g_ramp/g_sim_adc/g_state`，
RTT 三通道（Terminal / Telemetry / Log）。已烧进内部 Flash 并用 J-Link CLI 验证运行
（`g_tick` 递增、`0x24000000` 读到 `"SEGGER R"`）。原内部 Flash 备份在
`H750_bench\backup_internal_flash.bin`。

### 10.2 实机暴露并修掉的问题

| 现象 | 根因 | 修法 |
| --- | --- | --- |
| 芯片 ID 显示 `0x00000000` | H7 的 DBGMCU 在 `0x5C004000`，不是 `0xE0042000` | 读不到时回退到 H7 基址，现已显示 `0x00000450` |
| 界面永远停在「连接中…」 | 探针被占用时 `JLINKARM_Open/Connect` 一直阻塞，没有超时 | 后台任务 8 s（连接）/30 s（器件导入）超时，放弃并 detach 卡住的线程，界面解锁并给出可操作提示 |
| 超时后界面自相矛盾（徽章「已连接」、状态行「连接超时」） | 被放弃的线程迟到成功，驱动已开但状态机没跟上 | `recover_abandoned_connect()`：检测到驱动已打开就补成 Connected 并补扫 RTT 通道 |
| 实机扫不到 RTT 控制块 | 默认扫描窗口只有 `0x20000000..0x20040000`，H7 把 `.data` 放在 AXI `0x24000000` | 默认扫三段（`0x20000000`/`0x24000000`/`0x30000000`），块大小 1 KB → 4 KB |

### 10.3 未解决
- 连接 `STM32H750XB` 时 J-Link 会弹 `J-Link script: File function InitStep() returned
  with error code -1`，把连接线程堵住直到手动关闭。同样的 `device/speed/connect` 用
  J-Link CLI 完全正常，怀疑是 `JLINKARM_ExecCommand("Device = ...")` + `Connect()` 这条
  路径触发设备定义里的脚本；下一步试 `SetDeviceFamily` 或连接后重设设备。
### 10.4 实机复测清单（探针恢复后按此顺序做）

| # | 操作 | 期望 |
| --- | --- | --- |
| 1 | 探针插好、板子**独立供电**，`JLink.exe -device STM32H750XB -si 1 -speed 4000 connect` | 输出 `Cortex-M7` 与 `O.K.`（只有 `Failed to initialize DAP` 说明目标没起来/没供电/swd 排线松） |
| 2 | SimpleDebug 选 STM32H750XB → 连接 | 徽章「已连接」，芯片 ID `0x00000450`，无 `InitStep()` 弹框；日志出现「发现 3 个 RTT 通道」 |
| 3 | RTT 面板 | 三个通道复选框都勾上；收到 `tick=` / `pulse` / `log:` 行，多通道时有 `[chN]` 前缀 |
| 4 | RTT 选项：行首加时间戳 + 按十六进制显示 | 每行带 `[hh:mm:ss.mmm]`；勾十六进制后变成 16 字节一行的转储 |
| 5 | 波形 → 选择变量 → 选 `g_sine/g_cos/g_ramp/g_sim_adc` → 启动监视 | 表格「当前值」跳动；曲线随 1 kHz SysTick 变化（正弦 ~±1，ramp 锯齿，adc 0~4095） |
| 6 | 烧录面板 → 开始烧录（HEX = `bench.hex`） | 日志出现 J-Link 回显（`Downloading`/`Verifying`），状态回空闲，提示烧录成功 |
| 7 | 终端面板 | 自动起 cmd，`ver`/`dir` 正常；重启按钮能换 shell |
| 8 | UI：拖标签成浮动、拖回、隐藏全部面板看「空区域」提示、重置布局 | 无空洞、无裁切、无 ImGui 断言 |
### 10.5 验证进度（截至 2026-12-01 21:36）

| 项 | 结果 | 证据 |
| --- | --- | --- |
| 干净重建 | ✅ | 删 `build/` 重配重编：0 error / 0 warning，exe 1,321,472 B |
| 启动冒烟 | ✅ | `running=True responding=True title='SimpleDebug'` |
| 连接握手 | ✅ | 真机：J-Link V9 + Cortex-M7，VTref 3.288 V |
| 芯片 ID | ✅ | 修 DBGMCU 基址后显示 `0x00000450` |
| 连接超时 | ✅ | 日志 `连接超时：探针被其它程序占用…` |
| 迟到成功恢复 | ✅ | 驱动迟到打开后徽章/状态一致 |
| 演示模式（假数据源） | ✅ | `发现 2 个 RTT 通道` + `[ch0]/[ch1]` 数据 |
| RTT 三通道（真机） | ⬜ 待目标在线 | 探针 `Failed to initialize DAP`（目标未应答） |
| 波形采样（真机） | ⬜ 待目标在线 | 依赖连接 + `g_sine` 等符号 |
| SimpleDebug 烧录 | ⬜ 待目标在线 | — |
| 终端 | ✅（无硬件可测） | `ver` 输出 `Microsoft Windows [Version 10.0.26200.9974]` |
| UI 拖拽/隐藏/重置 | ✅ | 空区域提示、浮动窗口夹取、分隔条高亮均实测 |
| `InitStep()` 是否已修 | ⬜ 待目标在线 | 已改为 Commander 同序连接，待复测 |

> 目标未应答（`Failed to initialize DAP`）时按 §10.4 第 1 项先排查供电与 SWD；
> 探针能握手但目标不响应，SimpleDebug 侧会在连接失败信息里直接给出排查顺序。