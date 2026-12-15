# 决策记录：GUI 逐流内存爬升定性为「碎片/arena 饱和型次线性增长」，暂不改码

**日期**：2026-12-15
**版本**：v1.0.6（调查结论，无代码变更）
**状态**：已采纳（暂不改码；设复测触发条件）

## 问题

GUI 截图识别会话中 `PrivateMemorySize64` 逐流增长，是泄漏还是可接受形态、要不要改码。起源：单流试跑实测 +85MB、七流 VA/VC 对照测得稳态 +2.4MB/流。

## 测量方法

- 驱动脚本：`perf_soak.ps1`（50 流）与 `perf_t8.ps1`（7 流 VA/VC 对照），均在 New 目录；每流过五层判据闸——L1 窗口 rect + foreground 回读、L2 状态条哈希(tcap) + 桌面角覆盖层哈希(ovl)、L3 状态条 settle+1.5s 静默、L4 %TEMP% shot mtime 硬闸。soak 50/50 全绿（tries=1、gate=OK）。
- 采样点：每流拖拽后 settle + 2s 的 priv；分块斜率按 10 流一块计算。

## 数据

- idle 89.1MB → s1 138.1MB（**一次性 +49.0MB**：引擎构造 + ORT arena 2048MB 上限注册 + 首流保留）→ s50 200.6MB；end priv 205416KB / ws 173448KB。
- 块斜率（10 流一块，MB/流）：**1.85 → 1.44 → 1.36 → 0.87 → 0.73**，次线性递减。
- VA/VC 对照（auto_copy + toast 开 vs 关）：end idle 152.8 vs 153.3MB → 两开关**零内存影响**；diag 日志证实 VC 全程无 `auto_copy` 行。
- diag 硬证据（`OCR_qf_diagnose.log`）：两序列均 flow1 `sameEngine=0` + arena 注册、flow2-7 `sameEngine=1`（引擎常驻复用）；每流常量 grabScreen 11,059,200B（2560x1440x4 全屏缓冲）、覆盖层每流新 hwnd、worker 线程每流新建。

## 归因

1. **引擎/arena 不是逐流增长源**：`g_engine` 进程内常驻复用（app/ui/ui_state.hpp:286-289、ui_flow_work.cpp:253-286 sameEngine 判定），arena 上限仅 flow1 注册一次。
2. **逐流瞬态 +30~50MB、<0.5s 回落**：全屏 grab 14.7MB + 覆盖层位图 + 识别缓冲；steps 轨迹显示 ~140ms 尖峰后回落。
3. **稳态残差 0.7~2.4MB/流且块斜率递减**：形态似堆碎片 / arena 增长饱和，而非固定斜率真泄漏；与 auto_copy/toast 无关（VC 同斜率）。

## 决策

- **暂不改码**：几十流会话量级可接受；数百流外推 ~250-280MB 封顶，仍在桌面应用合理区间。
- **复测触发条件**：真实会话达数百流仍见 >1MB/流 残差，或单会话 priv >300MB。
- **触发后插桩顺序**：① 覆盖层窗口销毁路径（app/screen_capture.cpp，hwnd 每流新建）② ORT arena 复用碎片 ③ worker 线程栈归还；每流在 overlay close 与 recognize 前后各采一次 priv 定位残差归属。
- **关联已知项**：`rec.arena_limit_mb=2048` 默认值（v1.0.6）已把 arena 驻留上限住；本残差发生在 2048MB 上限之内，与 arena 上限设置无关。

## 证据与工具链踩坑

- 报告：New/perf_t8_report.md（含第 5 节 soak 全 50 流序列与块斜率）；脚本：New/perf_soak.ps1、New/perf_t8.ps1、New/perf_t9_trial.ps1。
- 踩坑三条：① config.ini 键名带前缀（`ui.auto_copy`、`ui.toast_enabled`），解析器对未知键**静默忽略**回落默认值——对照脚本写错键名不报错只失真；② PS 5.1 `Add-Type -MemberDefinition` 嵌套 struct 类型名是 `Namespace.Class+Struct`，双顶层类用 `-TypeDefinition` 最稳；③ `Get-Process` 取窗口实例须 `Where-Object MainWindowHandle -ne 0` 过滤，否则 rect 全 0、点击落空。