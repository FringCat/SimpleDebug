# 野火 STM32H750XB 真机验证记录

探针 J-Link V9 (S/N 602711895, Firmware May 7 2021, VTref 3.29V)，目标 Cortex-M7 r1p1
(CPUID `0x411FC271`, DPIDR `0x6BA02477`)。

台架固件在 `D:\A-Work\AAA_projects\H750_bench`（`bench.elf` / `bench.hex`，自写 Minimal
RTT + 演示变量），内部 Flash 原始内容备份为 `backup_internal_flash.bin`（131072 字节）。

## 已验证通过（真机）

| 项 | 证据 |
| --- | --- |
| 连接握手 | 日志 `连接 / 连接中… / 已连接`；接口顺序改为 `TIF → SetSpeed → Device → Connect` 后 `J-Link script: File function InitStep() returned with error code -1` 不再出现 |
| 芯片 ID | 会话卡片 `0x450`（H7 DBGMCU 基址 `0x5C004000` 回退生效） |
| 连接超时 | 探针被占用时 8s 后日志 `连接超时：探针被其它程序占用…`，界面解锁 |
| RTT 通道发现 | `发现 3 个 RTT 通道`（多区间扫描 DTCM/AXI/D2 生效，修复前为 0） |
| 烧录全流程 | `erase → loadfile → Programming [100%] → Verifying [100%] → O.K.`，`Program speed: 2977 KB/s`，`# exit code: 0` |
| 烧录成功判定 | 日志 `烧录完成`（修复前误报「烧录失败（J-Link 报告错误，退出码 0）」） |
| 烧录后自动重连 | 烧完 1s 内 `连接 / 连接中… / 已连接` + `发现 3 个 RTT 通道` |
| 终端 | `ver` 输出 `Microsoft Windows [Version 10.0.26200.9974]` |
| UI 拖拽/布局 | 停靠分隔条、标签拖出成浮动窗、浮动窗移动/缩放/重新停靠、面板内分隔条、空区域提示 + 恢复默认布局 |

## 待完成

1. **RTT 面板可见数据**：手工点右下角 `RTT` 标签即可（`发现 3 个 RTT 通道` 已证明通路正常），
   期望看到 `[ch0] tick=… vbus=… rpm=…` 与 `[ch1] pkt …` 交替。
2. **波形采样**：`选择变量` → 勾 `g_sine` / `g_cos` / `g_ramp` / `g_sim_adc`，
   地址分别为 `0x24000D08` / `0x24000D04` / `0x24000D00` / `0x24000CFE`。
3. 把上述两项结果补进本文档的表格，然后提交。

## 走过的弯路（别再试）

- 让 RTT 成为默认选中标签页，三种办法都无效：
  1. 调换 `DockBuilderDockWindow` 的顺序 —— 不决定选中页；
  2. `node->SelectedTabId = GetID(rtt_name)` —— 编译通过但 `DockBuilderFinish` 后会被 tab bar 覆盖；
  3. 首帧 `ImGui::SetWindowFocus()` —— 隐藏的停靠页拿不到焦点。
  结论：不值得为「默认页」改代码，手工点一下即可。

## 环境注意

- 探针被 `JLinkGUIServer.exe` 占用时连接会弹模态框，该模态框会阻塞同进程所有输入，只能结束进程恢复。
- 烧录走外部 `JLink.exe`，它会抢走探针，所以烧完必须重新连接（现已自动重连）。
