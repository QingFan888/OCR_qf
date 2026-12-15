# OCR_qf 架构文档

> 本文档描述 OCR_qf 的**分层架构、模块划分、数据流与线程模型**，以及各层的关键常量与设计决策。
> 面向：需要理解代码结构、新增功能或排查问题的开发者。
>
> 相关文档：[`USAGE_GUIDE.md`](USAGE_GUIDE.md)（使用指南）、[`API_REFERENCE.md`](API_REFERENCE.md)（HTTP / DLL / CLI 接口契约）、[`TESTING.md`](TESTING.md)（测试）、[`engines/onnx/README.md`](../engines/onnx/README.md)（onnx 引擎细节）。

---

## 1. 设计原则

OCR_qf 的核心思想是 **"一套核心逻辑，多种部署形态"**：

- **核心与外壳分离**：OCR 识别与翻译的实现全部收拢在 `core/` + `engines/`（无 UI 依赖的纯 C++），GUI / CLI / HTTP / DLL 只是不同的"外壳"，按各自的部署需求组合核心层。
- **门面模式**：`core/session.{hpp,cpp}` 作为统一门面，配置加载、OCR、翻译、JSON 序列化只实现一次，四个外壳都调用它。
- **引擎插件化**：`IOcrEngine` 接口（`start` / `recognize` / `stop` / `name`）统一四种 OCR 引擎，`createOcrEngine(cfg)` 工厂按 `EngineType` 分发。
- **纯逻辑可测试**：与 ORT / UI 无耦合的纯几何/文本逻辑（阅读顺序排序、l/1 检测、分块去重）拆成独立文件，可单元测试。

```
                 ┌──────────────────────────────────────────────┐
                 │              core / engines（共享核心）         │
                 │  session.cpp（门面：配置/OCR/翻译/JSON/常驻）    │
                 │  ocr_engine.cpp（引擎调度工厂）                 │
                 │  translator.cpp（翻译后端调度）                 │
                 │  engines/{ai,onnx}（注册表模式）              │
                 │  engines/translate/（4 个翻译后端）            │
                 └──────────────────────────────────────────────┘
                           │ 复用
     ┌─────────────────────┼─────────────────────────┐
     ▼                     ▼                         ▼               ▼
  GUI (OCR_qf.exe)   CLI (ocr_qf_cli.exe)   HTTP (ocr_qf_http.exe)  DLL (ocr_qf_api.dll)
  EUI-NEO 图形界面    一次性进程             常驻 RESTful 服务         纯 C ABI 库（宿主内嵌）
```

---

## 2. 分层结构

| 层 | 内容 | 说明 |
|---|---|---|
| **配置层** | `config/app_config.{hpp,cpp}` | `AppConfig`（引擎/后端/路径/UI/外部开关/分块/二次识别/增强预处理/会话选项/TLS 开关/HTTP 令牌/诊断日志/抓屏开关与超时），`loadConfig`/`saveConfig` 读写 `config.ini`（key=value，42 个 key）；`validateConfig()` 集中钳制全部数值范围，load/save 两侧共用。`config.ini` 不入库（含 api_key），仓库只留 `config.example.ini` 模板 |
| **门面层** | `core/session.{hpp,cpp}` | `loadRuntimeConfig`（按 baseDir 解析相对路径）、`runOcr`/`runTranslate`、JSON 序列化、`OcrSession`（引擎常驻 + `std::mutex` 互斥；请求级配置经 `recognize/translate` 参数传入，不污染基线，并发隔离） |
| **引擎层** | `core/ocr_engine.cpp`、`core/translator.cpp` | `createOcrEngine(cfg)` 经**注册表**（名字 → 工厂，`registerOcrEngine`）分发；2026-12-09 起 tiny/paddle 移除，新引擎注册即可接入；翻译后端同理 |
| **引擎实现** | `engines/{ai,onnx}` | 各自实现 `IOcrEngine`；onnx 另有 `det_tile.*`（分块几何）、`enhance_crop.hpp`（增强预处理）纯逻辑辅助；`core/pipe_utils.*`（base64/utf8ToWide 共享实现，ai/翻译引擎使用）。历史：`core/pipe_reader.*`（带超时管道读）随 tiny/paddle 子进程路线于 2026-12-09 移除 |
| **后处理** | `core/types.hpp`、`core/text_fix.cpp` | `OcrResult`（阅读顺序排序 `sortInReadingOrder`、分段渲染 `buildSegmented`）、`looksLikeOneForEll`（l/1 混淆检测） |
| **纯逻辑单元** | `core/ctc_decode.hpp`、`core/refine_crop.hpp`、`core/refine_select.hpp`、`core/block_dedup.hpp`、`core/json_extract.hpp` | 从 `ort_engine.cpp` 抽出的无 ORT/UI 依赖单元：CTC 解码、refine 放大裁剪几何、二次识别候选选择/合并、文本级去重；`json_extract`（M1）收敛各引擎重复的 JSON 字段提取；各有独立测试目标 |
| **无头抓屏** | `core/screen_grab/screen_grab.{hpp,cpp}` | **无交互**抓屏模块（2026-12-09 新增，CLI/HTTP/DLL 共用）：从 `app/screen_capture.cpp` 提取 `grabScreen` / `regionToBmp` 为可独立单测的纯函数，提供 `grabScreenRegion`（整屏/窗口/矩形）+ `clampRect` / `findWindowRect` / `grabFullScreen`。零 EUI-NEO 依赖，只依赖 Win32（user32/gdi32）+ 标准库；不依赖 core/session（避免循环依赖），调用方自己把 `Shot::bmp` 喂给 `runOcrAndTranslate`。与 `app/screen_capture.cpp`（**有交互**框选，覆盖层 + 消息循环）分工明确。2026-12-15 A1 起 `app/screen_capture.cpp` 也复用 `grab::regionToBmp` / `grabFullScreen`（本地拷贝与 `g_screenW`/`g_screenH` 已删）；`regionToBmp` 增第 7 参 `dibStride`（0 = 默认 `dibW*3`，供传 GetDIBits 的 4 字节对齐行跨度） |
| **外壳层** | `app/`（GUI）、`cli/`、`http/`、`dll/` | 四种形态各自的入口，复用核心层 |

### 2.1 配置键（`config/app_config.cpp`）

`AppConfig` 共 42 个 key，全部在 `loadConfig`/`saveConfig` 中成对出现。关键分组：

| 分组 | key | 说明 |
|---|---|---|
| 引擎 | `engine`、`paths.*` | 引擎选择与路径（相对路径按 exe/DLL 目录解析）。⚠ `ai.provider` 已于 2026-12-10 删除——5 家服务商全走 OpenAI 兼容接口，该键无消费点，厂商差异由 `ai.api_url` / `ai.api_key` / `ai.model` 表达 |
| 翻译 | `translate.*` | 后端选择 + 各后端参数（URL/Key/模型） |
| 界面 | `ui.*` | `auto_copy`（默认开）/ `toast_enabled` / `font_size` / `tray_on_close` / `toast_*` |
| 检测 | `det.tile_size` | onnx 分块检测块大小（默认 384，0=关闭，64~4096） |
| 识别 | `rec.refine`、`rec.refine_threshold`、`rec.enhance` | onnx 低置信度二次识别开关（默认开）与阈值（默认 0.75，0.1~0.99）；二次识别 crop 的灰度化 + CLAHE 增强预处理开关（默认开，需配合 `rec.refine=1`） |
| 性能 | `rec.intra_threads`、`rec.graph_opt` | onnx 会话选项：推理线程数（0=自动，归一到 min(逻辑核数, 8)）与图优化等级（默认 1=ORT_EXTENDED）；改后需重启引擎 |
| 内存 | `rec.arena_limit_mb` | onnx 内存 arena 上限（MB，**默认 2048**，256~16384；`0`=关闭上界恢复旧行为）：>0 时注册带上限的共享 arena 并 `DisableCpuMemArena` 关掉 session 默认 arena（2026-12-10 新增，A/B 实测定理：只注册 env 级 allocator 不关 session arena 拦不住 mem_pattern 的暴涨）；改后需重启引擎 |
| 外部入口 | `external.*` | CLI/HTTP/DLL 开关 + HTTP 端口/绑定地址/访问令牌（`external.http.token`，非回环 bind 时必填，fail-closed）+ **抓屏开关与超时**（`external.http.interactive_capture` 默认关、`external.http.capture_timeout_sec` 默认 60 秒，合法域 10~300，2026-12-09 新增，为第二步覆盖层接入预留） |
| 安全 | `security.allow_invalid_cert` | TLS 证书校验放宽开关（默认 `0`=严格校验；`1` 仅企业代理/自签场景，只影响 HTTPS。P0-SEC1 修复：旧代码无条件忽略证书错误） |
| 诊断 | `diag.enabled` | 诊断日志开关（默认 `0`=关）。开启后写 `OCR_qf_diagnose.log`，单文件超 2MB 自动轮转（P2-5）。2026-12-15 B5 归一：`diag::dlog`（`diag::log` 别名，`app/diag_log.hpp`）为全项目诊断日志单一入口；`core/diag_switch.hpp` 只留跨层共享开关（`diagEnabledSlot`/`setDiagEnabled`/`isDiagEnabled`）+ 轮转常量；`engines/onnx/ort_refine.cpp` 的 `refineDiagLog` 改转发 `diag::dlog`（删自带 writer） |

> **路径不污染原则**（见 `docs/decisions-engine-path.md`）：`cfg` 保留**原始相对值**；仅在真正需要绝对路径处（引擎可用性检测、`doWork` 启动引擎）用 `resolvedEnginePaths()` 临时解析。`saveConfig` 永远写相对值，config.ini 不被绝对路径污染，目录搬迁后仍可用。

> **校验集中化**：`validateConfig(AppConfig&)` 统一钳制全部数值范围（`det.tile_size` 0/64~4096、`rec.refine_threshold` 0.1~0.99、`rec.intra_threads` 0/1~256、`rec.graph_opt` 0/1、`ui.font_size` 10~40、`ui.toast_duration_sec` 0~10、`ui.toast_font_size*` 8~48、`external.http.capture_timeout_sec` 10~300，NaN 回落默认），`loadConfig` 末尾与 `saveConfig` 落盘前各调用一次；设置页手动 onChange 也改调同一套 clamp 函数，保证 GUI/CLI/HTTP/DLL 与落盘行为一致，config.ini 永远合法。单元测试 `validate_config_test`（181 断言，2026-12-10 累计新增 no_window / follow_ui / 早期读取 / 默认值调整 / 线程数归一 / `ai.provider` 废弃与 `online_api_model` 各例）。
>
> **配置不入库**（2026-12-08，P2-SEC3）：`config.ini` 含 API key 敏感字段，已从 git 跟踪移除（`.gitignore` 忽略 `/config.ini`），仓库只保留 `config.example.ini` 模板；历史提交从未包含非空 key，无泄露记录。

---

## 3. GUI 模块（`app/`）

### 3.1 代码组织（2026-12-07 拆分）

原 `app/main.cpp` 1900+ 行混杂全部 GUI 逻辑，已按职责拆分；`main.cpp` 仅保留入口 + compose 骨架 + 侧边栏（约 325 行）：

| 文件 | 职责 |
|---|---|
| `app/main.cpp` | 入口：`dslAppConfig`（托盘开关读取、单实例互斥体 + `releaseInstanceMutex()`）、`compose` 骨架、侧边栏、三个 `renderXxxPage()` 分派、托盘重启/退出请求消费 |
| `app/launcher.cpp` | 统一入口 `OCR_qf.exe`：默认 GUI，`--cli` / `--http` 用 `CreateProcessW` 转发（透传 stdout/退出码） |
| `app/tray.cpp` | 自写 Win32 系统托盘（`NIF_MESSAGE` 回调模式，中文菜单「显示/重启/退出」，左键恢复），shadow 掉 SDK 内置托盘；`g_restartRequested` / `g_exitRequested` 两个 atomic 标志 + `eui_tray_consume/peek_restart_requested()` / `eui_tray_consume/peek_exit_requested()` C 桥接 |
| `app/screen_capture.{hpp,cpp}` | 屏幕截图 + 框选覆盖窗（支持取消）；选区外暗化系数 `kDim = 150`。2026-12-15 A1 选区直抓：全屏抓屏仅供覆盖层暗化预览（`grab::grabFullScreen` → `g_screenBmp`，`PreviewBmpGuard` 会话结束即释，idle 基线 −11MB）；覆盖窗销毁后 `grabRegionToBmp` 对屏幕 DC 直接 BitBlt 选区尺寸区域 → GetDIBits 24bit（行跨度 `paddedRow=(rw*3+3)&~3`，修 4 字节对齐溢出闪退）→ `grab::regionToBmp` 恒等裁切编码，不再整屏快照 + 裁切。固有取舍：预览 = 冻结快照（会话开始抓），最终输出 = 实时像素（选区结束瞬间抓） |
| `app/ui/ui_state.{hpp,cpp}` | `AppState` / `RenderState`、状态锁 `g_stateMtx`、引擎缓存 `g_engine`、配置加载、`engineAvailable` 检测、阈值常量 |
| `app/ui/ui_flow.{hpp,cpp}` | `runFlow` / `doWork`（OCR 主流程）、`restartApp()`（保存配置/关引擎/释放互斥体/启新进程/退出旧进程）、`exitApp()`（保存配置/关引擎/释放互斥体/退出，2026-12-10 新增）、剪贴板、Toast 弹窗、刷新线程 |
| `app/ui/ui_theme.{hpp,cpp}` | 语义化主题系统：`UiThemeName`（6 套配色枚举）、`UiTheme`/`UiPalette`/`ThemeColor`/`ToastColors`（应用自有颜色类型，**不依赖 SDK 头**，见 §3.4）、`resolveUiTheme()`、名称↔字符串互转 |
| `app/ui/ui_names.hpp` | 引擎/后端/输入源名称表（`inline constexpr`） |
| `app/ui/ui_widgets.{hpp,cpp}` | 通用构件：`addCard` / `addInfo`（ⓘ 提示浮层）/ `addInput` / `addCheckboxWithTip`、`Style`、`SetCtx` |
| `app/ui/ui_recognize_page.{hpp,cpp}` | 识别页：结果卡片、警示横幅、分段渲染、复制/清空按钮、原文与译文折叠、性能磁贴 |
| `app/ui/ui_settings_page.{hpp,cpp}` | 设置页：界面（**主题切换** / 字号 / 托盘）/ 识别后行为（自动复制 + 提示弹窗开关与样式）/ AI / 引擎路径（含分块检测、二次识别、增强预处理、会话选项）/ 翻译参数 / 应用（重启） |
| `app/ui/ui_external_page.{hpp,cpp}` | 外部入口页：CLI / HTTP / DLL 开关、HTTP 端口地址 |

### 3.2 页面渲染约定

- 统一接口 `renderXxxPage(eui::Ui& ui, const RenderState& rs, AppState& live, const widgets::Style& style, float inW)`。
- `rs` 是渲染快照（只读，`compose` 开头一次性拷贝）；`live` 是真实状态（写回时加 `g_stateMtx` 锁）。
- 构件回调（`onChange`/`onClick`）通过 `SetCtx{&live, tipZ, refresh}` 承载状态指针、tip 计数器与是否刷新。
- **线程规则**：渲染线程只读快照；交互线程写回加锁；绝不把锁跨 OCR/翻译耗时调用持有。
- **跨帧回调不得捕获 compose 局部变量**：`onPress` / `onDrag` / `onRelease` 等交互回调在**后续帧**派发，捕获的 compose 局部引用届时已析构（悬垂）。跨帧数据必须存 `ui.state<T>(id)`（按元素 id 隔离）。`onDrag` 的 `DragEvent` **不带 bounds**（`onPress`/`onRelease` 带），故原点必须在 press 时缓存。
- **命中层必须是 stack 的第一个子元素**：`hitTest` 按 `orderedChildren` **逆序**遍历（`runtime_input.h:168`），而 `orderedChildren` 按 zIndex 升序 stable_sort，故逆序 = **后构建的先命中**。若把装饰性 rect 建在交互载体之前，它会抢走命中；一旦它 interactive 就成为 `capturedInteractionId()` 的捕获目标（`runtime_input.h:19`），后续 drag 事件全喂给它 → 交互失效。装饰 rect 不要挂任何回调。
- **键盘回调需要显式 `focusable`**：`onKeyEvent` 只派发给 `focusedId_` 指向的元素（`runtime_input.h:446`），而 `onPress`/`onDrag`/`onRelease` **不会**自动设 `focusable`（`dsl.h:960-975`；只有 `onClick`/`onKeyEvent`/`onTextInput`/`onFocusChanged` 会）。需要键盘交互的元素必须显式 `.focusable()`，并用 `.tabStop(false)` 避免插入 Tab 顺序。

### 3.3 单实例、托盘与应用重启

- **单实例**：`dslAppConfig()`（SDK 最早可控注入点）用命名互斥体 `Local\OCR_QF_SingleInstance` 检测；已有实例时按窗口标题前缀 `OCR QF` 找到并激活，新进程 `ExitProcess(0)`。
- **托盘**：`ui.tray_on_close=1`（默认）时点「X」缩进托盘，托盘右键「退出」才退出；开关在**下次启动**生效（SDK 在窗口/托盘初始化前读取）。右键菜单为「显示 / **重启** / 退出」。
- **应用重启**（`restartApp()`，`app/ui/ui_flow.cpp`）：设置页「应用」卡按钮与托盘菜单「重启」共用同一入口。时序：保存配置（`saveConfig` 落盘）→ 关闭常驻引擎（`g_engine->stop()` + reset）→ `releaseInstanceMutex()`（`CloseHandle`，命名互斥体最后一个句柄关闭即销毁）→ `CreateProcess` 启动新进程（`--gui`）→ `ExitProcess(0)` 结束旧进程。**关键时序**：互斥体释放必须先于启动新进程，否则新进程会误判「已有实例」而激活旧窗口后自杀；释放后新进程走「新实例」分支正常启动，不执行窗口枚举。托盘侧：窗口过程置位 `g_restartRequested` → 刷新线程 `eui_tray_peek_restart_requested()` 驱动 `requestUpdate` → `compose`（UI 线程）`eui_tray_consume_restart_requested()` 消费并调 `restartApp()`——绕开 SDK 主循环只认 Show/Exit 的限制，保证重启在 UI 线程执行。
- **应用退出**（`exitApp()`，2026-12-10 新增）：设置页「应用」卡「退出」按钮与托盘菜单「退出」共用同一入口。时序与重启前三步一致：保存配置 → 关闭常驻引擎 → `releaseInstanceMutex()` → `ExitProcess(0)`，**不启动新进程**。托盘侧走独立的 `g_exitRequested` 标志（`eui_tray_consume/peek_exit_requested()`），而非 SDK 主循环的 Exit 通道——SDK 的 Exit 消费后走 `glfwSetWindowShouldClose` 正常关窗路径，会跳过「保存配置 + 关引擎 + 释放互斥体」三步收尾；走应用层通道保证退出前配置已落盘、引擎已释放、互斥体已归还。两者共用忙碌保护（`g_busy` 为 true 时拒绝并提示）。

### 3.4 语义化主题系统（`app/ui/ui_theme.*`）

- **目标**：把散落在 compose / 各页面的硬编码颜色统一为语义化主题配置，提供 6 套主流配色（`Blue` 蓝 / `Green` 绿 / `Purple` 紫 / `Orange` 橙 / `Red` 红 / `Dark` 深色），设置页「界面」卡切换即时生效（写 `cfg.ui_theme` + `saveConfig` + `requestUpdate`），只改颜色、不改布局与交互。
- **数据结构**：`UiTheme{ UiPalette palette; ThemeColor accent; ThemeColor warn; ToastColors toast; }`。`UiPalette` 承载 7 个语义色（background/primary/surface/surfaceHover/surfaceActive/text/border）+ `dark` 明暗标记；`accent` 为文字强调色（品牌图标、分段选中/主按钮等交互态，**不再用于卡片标题与指标数值**——见 §3.5 视觉层级收敛）、`warn` 为警示色、`toast` 为「复制成功」提示弹窗的 Win32 DIB 字节色（背景/边框/两行文字）。
- **配色设计依据**（`tools/palette_check.py` 用 WCAG 相对亮度法逐对校验）：① 主辅点三级（60-30-10）——主色为大面积低饱和中性底（背景/表面，带 2-3% 主题色相偏移），辅色为 primary 填充与 accent 文字强调（同一色相家族派生），点缀为 warn（只出现在低可信度横幅）；② 明度阶梯——暗色主题「背景最暗 → 表面亮约 8-10% 亮度 → hover/active 逐档提亮」，浅色主题「表面纯白、背景浅灰、hover/active 逐级加深」；③ 饱和度控制——底低饱和、彩色中等饱和，accent 暗色提亮/浅色压暗，所有文字组合 ≥ 4.5:1；④ warn 按明暗分别取值：暗色亮琥珀 (255,203,64)（横幅底 7.3:1）、浅色暗琥珀 (146,84,4)（横幅底 4.8:1），修正旧版统一琥珀黄在浅色横幅底仅 1.5:1 的问题。
- **与 SDK 解耦（关键设计）**：`ui_theme.hpp` **不** `#include "eui_neo.h"`，只用应用自有的 `ThemeColor`/`UiPalette`（0..1 浮点 RGBA，与 SDK `core::Color` 同布局但不同类型）。原因：Windows SDK `rpcndr.h` 有 `#define small char`，若某翻译单元先包含 `<windows.h>`（经 `ui_state.hpp` 等）再包含 SDK `theme.h`，其 `float small = 6.0f;` 会被宏替换成 `float char`（C2632）。主题色是纯数据，用自有类型承载即可彻底解除与 SDK 头包含顺序的耦合。
- **包含顺序约定**：凡需要 SDK 类型/常量的翻译单元（`ui_theme.cpp`、各页面 `.cpp`、`main.cpp`、`ui_widgets.hpp`）必须**先** `#include "eui_neo.h"` **再**包含任何 `<windows.h>`；`ui_widgets.hpp` 因 `Style::th` 需要 `ThemeColorTokens` 而显式包含 SDK 头，并置于 `ui_state.hpp`（内含 `<windows.h>`）之前。
- **类型转换**：`main.cpp` 的 `tokensFromPalette()` 把 `UiPalette` 逐字段转成 SDK `ThemeColorTokens`（`metrics` 尺寸 token 用 SDK 默认值——主题只改颜色不改布局）；`toSdkColor()` 把 `ThemeColor` 转成 `core::Color`（逐分量构造，因 `core::Color` 无接受 `app::ThemeColor` 的转换运算符）。
- **toast 适配**：`doWork` 在 worker 线程内 `resolveUiTheme(cfg.ui_theme).toast` 取出配色（纯值计算、无共享状态，跨线程安全），随文本/时长/字号一起捕获进独立线程的 `showToast()`，保证「复制成功」提示框适配所有主题。

### 3.5 视觉层级收敛与布局呼吸空间（2026-12-08）

参照 Umi-OCR 等成熟工具的「标签中性、颜色只给交互态」原则，对识别页做视觉层级收敛与布局呼吸空间优化，**功能逻辑零变化**：

- **全局字体**：默认文本字体由「优设标题黑」艺术字体（`assets/YouSheBiaoTiHei-2.ttf`）切换为**微软雅黑**（`assets/msyh.ttc`，CMake POST_BUILD 从 `assets/fonts/msyh.ttc` 拷贝到 exe 旁）。艺术字体导致全界面中文观感突兀、拥挤；微软雅黑为正常无衬线字体，观感协调。图标字体保持 Font Awesome 不变。
- **强调色收敛**：卡片标题、引擎徽章、性能指标数值由强调色（accent）改为中性文字色（`th.text`，700/600 加粗已足够醒目）；强调色只保留给分段选中项、主按钮与品牌图标等交互态。避免「标题/徽章/数值全彩色」造成的视觉焦点混乱。
- **布局呼吸空间**：侧边栏宽度 188→168、内边距 14→12；主区外边距 18→16（窄屏 10）；内容限宽 760→820；卡片内边距由 `spacing.large`(20) 改为 `spacing.content`(12)——900 默认窗口下卡片内容区由约 596px 增至约 676px，消除「白色框内直接就是字体」的贴边感。**关键修复**：`main.cpp` 中 `inW = contentW - 2*spacing.large` 必须与 `addCard` 的 padding 同步改为 `spacing.content`——旧值用 20 而卡片实际 padding 12，导致卡片内容比卡片宽 16px、贴边溢出（用户反馈「距离一点没有间隔」的根因）。
- **侧边栏去边框**：侧边栏背景 rect 去掉 1px 边框（surface 与 background 已有明度差），消除浅色主题下的生硬分界线。
- **主标题降调**：页面标题 20px/700 → 18px/600，与卡片标题形成一致的层级节奏。

---

## 4. 核心数据流

### 4.1 OCR 识别管线（onnx 引擎为例）

```
图像（文件/剪贴板/截图/无头抓屏）
  → [无头抓屏分支] grab::grabScreenRegion(req) → Shot.bmp（BMP 字节，2026-12-09）
  → [GUI 截图分支] captureScreenRegion() → 覆盖窗框选 → grabRegionToBmp 选区直抓（A1，2026-12-15）
  → OcrSession::runOcr（门面：加载配置、启动引擎、计时）
  → OnnxEngine::recognize(img)
      ├─ det：整图 或 分块滑窗（det.tile_size>0 且 宽/高>1200px）
      │    分块：planTiles(边长=tile, 重叠=tile/4) → 每块原分辨率过 det.onnx
      │         → 偏移映射回原图 → dedupByIou(IoU 0.3 贪心 NMS) 去重
      │    整图：detResize(960 上限) → det.onnx → DB 后处理（unclip 1.4）
      ├─ cropQuad：多边形 → 4 顶点 → 透视矫正 → 竖排 rot90
      ├─ rec：crop → resize(H=48) → rec.onnx → CTC 贪心解码（6906 维字典）
      ├─ 组装 OcrResult.blocks（text / bbox / confidence）
      ├─ 二次识别（rec.refine 开启时）：低置信块放大 2 倍重识别，
      │    合并为一次 rec 批处理，更可信才替换（高置信块直通零开销）；
      │    rec.enhance 开启时低置信块 crop 先做灰度化 + CLAHE 增强再进 rec
      └─ 文本级去重（仅分块路径）：dedupByText 合并「文本相同 + 几何近似」
           的重复框（分块边界切开同一行时 NMS 漏网的重复），保留高置信/长文本者
  → OcrResult.sortInReadingOrder()   // 行聚类 → 行内按 x → 行按 y
  → fullText() / buildSegmented()    // 段落聚合拼接 + 分段（供 UI 着色）
  → JSON 序列化（session.cpp）        // CLI/HTTP/DLL 共用
```

**阅读顺序排序**（`core/types.hpp`）：中线并查集聚类成行（容差 0.5×较大行高）→ 行内按 x 排序 → 行按最小中线排序；幂等。行内重建时做**跨块行合并**：中线接近且水平有交集的块合并为单块（西文补空格、中文直拼、去除前导空格防双空格），置信度取均值、几何取并集包围盒——分块检测切开的两半块由此重新拼回整行。

**分段渲染**（`buildSegmented()`）：与 `fullText()` 拼接逻辑一致，但额外返回每段的文本与对应识别块索引（`-1` 为分隔符段）。UI 据此仅对问题块着警示黄。拼接规则：同行看间隙（≤0 直拼 / >0.35h 换行 / 西文补空格）；非同段距离 ≤2.0h 且垂直投影重叠则直拼；上一段以 `\n` 开头时禁止续行直拼。

### 4.2 文本后处理（`core/text_fix.cpp`）

`looksLikeOneForEll(text)` 检测「疑似 l/1 混淆」：字符 `1` 的左右相邻字符都是 ASCII 字母（如 `fu1Text`、`reco1gnize`）时返回 true。策略是**只标记不自动替换**（无法确定原图是单个 `l` 还是被吞的 `ll`），独立数字、版本号（`v1.0`）、中文语境（`共 1 个`）、首尾 `1` 均不触发。GUI 对命中的块标黄提示人工审核。

### 4.3 翻译管线

`createTranslator(cfg)` 按 `TranslateBackend` 工厂分发到 4 后端（MyMemory / OnlineApi / LocalHttp / LlamaCpp），逐次 start/stop（GUI/CLI）或常驻（HTTP 热缓存）。**翻译失败降级约定**：识别结果不丢弃——CLI/DLL 仍输出完整识别 JSON（exit 6），HTTP `/ocr*` 仍返回 200 + 识别数据（仅 `/translate` 路由返回 502）。

### 4.4 HTTP 外壳：请求解析与安全（`http/main.cpp` + `core/json_parse.*`）

HTTP 服务基于 Winsock 原生 socket，零外部依赖。2026-12-08 三项 P0 修复后的关键设计：

- **请求体解析**（P0-3）：`core/json_parse.{hpp,cpp}` 提供极简递归下降 JSON 解析器，只在「对象键位置」匹配键名——旧实现用纯子串 `find`，字段名互为子串时误命中（`my_image_base64` 命中 `image_base64`）。单趟扫描、游标只前进、深度上限 8 层防御畸形输入；非法 JSON 回 `400`。
- **Content-Length 三态校验**（P0-2）：`contentLength` 返回 `>=0` 合法长度 / `-1` 头缺失（按无 body）/ `-2` 声明了但非法（非数字/负数/超 16MB）。严格数字校验（拒绝 `atol` 静默接受的 `"12abc"`），`recvAll` 只有「按声明长度收满」才算成功。头名匹配大小写不敏感（RFC 7230）且要求处于行首。
- **认证 fail-closed**（P0-1）：`bind` 为回环地址时令牌可选；非回环地址必须配置 `external.http.token`（≥8 字符），否则拒绝启动（exit 2）。令牌经 `X-OCR-QF-Token` 头或 `?token=` 查询串传递，定长逐字节 XOR 比较（避免时序侧信道）；`/health` 与 `OPTIONS` 豁免。并发连接上限 16（`kMaxConcurrentConns`），超限回 `503` 不排队。
- **请求体上限**：`kMaxBodyBytes = 16MB`（4K 截图 PNG 2~8MB × base64 膨胀 1.37 倍留足余量），超限回 `413`。

---

## 5. 线程模型

| 形态 | 模型 | 说明 |
|---|---|---|
| GUI | UI 线程 + worker 线程 | `doWork` 在 worker 线程执行 OCR/翻译，结果经 `finish()` 一次性加锁提交；`compose` 只读快照 |
| CLI | 单线程一次性 | 无并发问题，进程退出即释放引擎 |
| HTTP | accept 循环 + 每连接 detached 线程 | OCR 由 `OcrSession` 内部 `std::mutex` 串行化；翻译/网络 I/O 并行；每请求用 `g_cfg` 本地副本防数据竞争 |
| DLL | 宿主多线程 | `g_mutex` 保护引擎与 `g_cfg`；每调用取配置本地副本；`init`/`shutdown` 由宿主控制 |

**引擎非线程安全**：OCR 引擎启动 0.3–10s，`recognize` 内部有状态（ORT session），所有形态都对 OCR 调用串行化；翻译与网络 I/O 可并行。

---

## 6. 关键常量

### 6.1 onnx det/rec 管线（`engines/onnx/ort_engine.cpp`）

| 常量 | 值 | 说明 |
|---|---|---|
| `kLimitSideLen` | 960 | det 缩放上限（长边超过则等比缩到 960） |
| `kThresh` | 0.2 | DB 二值化阈值 |
| `kBoxThresh` | 0.4 | 框内分数均值阈值 |
| `kUnclipRatio` | 1.4 | unclip 扩张系数（area×1.4/length） |
| `kMaxCandidates` | 3000 | 候选框上限 |
| `kMinSize` | 3 | 最小检测框边长 |
| `kRecH` | 48 | rec 输入高度 |
| `kMaxImgW` | 3200 | rec 输入宽度上限 |
| `kDictSize` | 6904 | CTC 字典大小（输出维 = 6906 = 6904 + blank + space） |

### 6.2 分块检测（`engines/onnx/ort_engine.cpp` + `det_tile.*`）

| 常量 | 值 | 说明 |
|---|---|---|
| `det.tile_size`（配置） | 384（2026-12-10 起默认开启，由 512 下调） | 分块边长；0 = 关闭（整图检测）；范围 64~4096，超范围钳制 |
| `kTileMin` | 64 | 分块最小边长（小于则不分块） |
| `kTileMax` | 4096 | 分块最大边长 |
| `kTileMinDim` | 1200 | 触发门槛：图宽或高 > 1200px 才分块 |
| `kTileDedupIou` | 0.3 | 跨块去重 IoU 阈值（贪心 NMS，保留置信度高者） |
| `kBlockDedupCenterFactor` | 0.8 | 文本级去重几何近似阈值：两框中心距离 < max(w,h)×0.8 视为同一文字（`core/block_dedup.hpp`） |
| 重叠 | tile/4 | 分块重叠量（`planTiles`），保证跨块文字至少被一块完整覆盖 |

> 分块只作用于 det 阶段：每块以**原始分辨率**进 det（≤960px 时跳过二次缩放），绕开整图 960px 缩放导致的小字漏检；rec 阶段不变（crop 后本来就到 48px 高）。

### 6.2b 低置信度二次识别（`engines/onnx/ort_engine.cpp` + `core/refine_select.hpp`）

| 常量 | 值 | 说明 |
|---|---|---|
| `rec.refine`（配置） | true（2026-12-10 起默认开启） | 低置信度二次识别总开关 |
| `rec.refine_threshold`（配置） | 0.75 | 触发阈值；范围 0.1~0.99，超范围钳制 |
| `rec.enhance`（配置） | true（2026-12-10 起默认开启） | 低置信块定向增强预处理开关：二次识别 crop 先灰度化 + CLAHE 再进 rec；需配合 `rec.refine=1`，高置信块不受影响 |
| `kRefineMinCropSide` | 20 | 块外接矩形任一边 < 20px 不放大（放大只会引入插值噪声） |
| 放大倍数 | 2.0 | 低置信块 crop 中心扩展 2 倍后重新透视识别 |
| CLAHE 参数 | clipLimit=2.0，tile 8×8 | `enhanceCrop()`：BGR→灰度→CLAHE 对比度增强→GRAY2BGR 回 3 通道（模型输入形状不变） |

> 流程：首次识别逐块得到行级置信度（CTC 选中字符最大概率均值）→ `selectRefineBlocks` 筛出「置信度 < 阈值 且 crop ≥ 20px」的块 → 每块以块外接矩形为中心放大 2 倍重新 crop（`rec.enhance` 开启时对 crop 做灰度化 + CLAHE 增强）→ 全部低置信块**合并为一次 rec 批处理**（避免逐块调用开销）→ `applyRefineBlocks` 仅当二次结果**更可信**才替换文本与置信度（几何保留首次值）。高置信块直通零开销；总识别调用 ≤2 次；二次识别失败静默保留首次结果。

### 6.3 GUI 阈值与截图常量

| 常量 | 值 | 位置 | 说明 |
|---|---|---|---|
| `kLowConfidenceThreshold` | 0.75 | `app/ui/ui_state.hpp` | 平均可信度低于此值 → 结果卡黄色警示横幅 |
| `kBlockLowConfidenceThreshold` | 0.75 | `app/ui/ui_state.hpp` | 单块置信度低于此值 → 该块标黄 |
| `kDim` | 150 | `app/screen_capture.cpp` | 框选覆盖窗选区外的暗化系数（0..255）。像素按 `kDim/255` 等比压暗三通道，150 ≈ 0.59 亮度；原值 100（≈0.39）偏暗、取景时看不清周围内容 |

### 6.4 ORT 会话选项（`engines/onnx/ort_engine.cpp` start()）

| 配置 | 值 | 说明 |
|---|---|---|
| `rec.intra_threads`（配置） | 0（自动） | ORT intra-op 线程数；0 = 自动（**2026-12-10 起按 `min(逻辑核数, kAutoIntraThreadsCap=8)` 显式设置**，见 `resolveIntraThreads`）；1~256 显式值原样使用；**需重启引擎** |
| `rec.graph_opt`（配置） | 1（ORT_EXTENDED，2026-12-10 起默认） | 图优化等级；0 = ORT_ALL；**需重启引擎** |
| `kAutoIntraThreadsCap` | 8 | 「自动」线程数的硬上限（`config/app_config.hpp`）：ORT 默认按全部逻辑核建**常驻** intra-op 线程池，高核机器上拖垮 GUI 响应；自动模式归一到 min(逻辑核数, 8)，显式配置不受此限 |
| 内存模式优化 | 始终启用 | `EnableMemPattern`：输入 shape 相同时复用内部内存分配（rec 固定 H=48 受益） |

> 实测（32 核机器，800×640 图）：默认 32 线程 ocr ~381ms；设 4 线程 ~56ms、8 线程 ~49ms（约 8 倍提速，避免超线程/频率争抢）——这是 `kAutoIntraThreadsCap=8` 的取值依据。会话选项只在 `CreateSession` 时生效，与 refine 的「即时生效」不同。
>
> ⚠ `graph_opt` 默认值 2026-12-10 起改为 1（ORT_EXTENDED，用户要求默认开启）。当时「对 PP-OCRv6_tiny 无收益」的实测（465→582ms）是**开启前的旧结论**，新默认下该收益是否仍成立尚未在新默认配置上复测——若后续基准显示有回退，优先怀疑 `rec.graph_opt`，可临时置 0 对照。

---

## 7. 关键设计决策

1. **转发不合并**（`app/launcher.cpp`）：GUI 是 WINDOWS 子系统（无 stdout），CLI/HTTP 是 CONSOLE 子系统（依赖 stdout）。合成一个 exe 只能二选一；转发保留子系统隔离与 stdout 行为（`STARTF_USESTDHANDLES` 透传句柄，不用 `AttachConsole`——它会重置 stdout 破坏重定向）。
2. **自写托盘 shadow SDK**（`app/tray.cpp`）：SDK 内置托盘菜单硬编码在 `eui_neo.lib` 里无法修改；在 C 桥接层 shadow 掉内置实现，`app_main.cpp` 的「点 X → 缩进托盘」逻辑不动，底层换自写版本（中文菜单、左键恢复、`NIF_MESSAGE` 回调修复事件投递）。
3. **分块只切 det 不切 rec**（`det_tile.*`）：det 是漏检源头（960px 缩放），rec 对 48px 高的 crop 不敏感；只切 det 改动面最小。
4. **跨块合并靠阅读顺序排序而非 IoU**（`core/types.hpp`）：分块两半块水平重叠 IoU 仅 0.14~0.24，去重阈值 0.3 无法合并；改用"中线接近 + 水平有交集"判定，在 `sortInReadingOrder` 的行重建阶段合并，既解决重复框又恢复整行文本。
5. **l/1 只标记不自动改**（`core/text_fix.cpp`）：`fu1Text` 无法确定原图是 `l` 还是被吞的 `ll`，自动替换可能引入新错误；标记 + 黄色高亮交人工审核更安全。
6. **二次识别「更可信才替换」**（`core/refine_select.hpp`）：放大重识别的置信度不一定更高（模糊图上放大可能更差），故仅当二次结果置信度高于原值才替换文本，几何保留首次值；全部低置信块合并为一次 rec 批处理，总识别调用 ≤2 次，避免逐块调用的开销。
7. **绝对路径不进配置**（`resolvedEnginePaths()`）：见 §2.1 路径不污染原则。

---

## 8. 构建目标一览（`CMakeLists.txt`）

| 目标 | 类型 | 内容 | 说明 |
|---|---|---|---|
| `OCR_qf` | EXE（WINDOWS） | `app/` + `ui/` + `core` + `engines` + EUI-NEO | GUI 统一入口，`/MD` 对齐 EUI-NEO 静态库。**唯一依赖 EUI-NEO 的目标**，受 `OCRQF_BUILD_GUI` 开关控制 |
| `ocr_qf_cli` | EXE（CONSOLE） | `core` + `engines` + `winhttp` | CLI |
| `ocr_qf_http` | EXE（CONSOLE） | `core` + `engines` + `ws2_32` + `winhttp` | HTTP 服务 |
| `ocr_qf_api` | SHARED | `core` + `engines` + `winhttp` | DLL |
| `ocr_qf_dll_test` | EXE | DLL 验证宿主 | 40 用例（含抓屏导出 14 例；部分需 `capture_phys_out.bmp`，见 [`TESTING.md`](TESTING.md) §2.5） |
| `ocr_qf_bench` | EXE | `core` + `engines` | 分段性能基准 |
| `reading_order_test` | EXE | `core/types.cpp` | 阅读顺序排序（19 断言） |
| `text_fix_test` | EXE | `core/text_fix.cpp` | l/1 检测（11 断言） |
| `tile_dedup_test` | EXE | `det_tile.cpp` | 分块规划/IoU/去重（21 断言） |
| `refine_select_test` | EXE | `core/refine_select.hpp` | 二次识别候选选择/合并（15 断言） |
| `block_dedup_test` | EXE | `core/block_dedup.hpp` | 文本级重复框去重（28 断言） |
| `validate_config_test` | EXE | `config/app_config.cpp` | 配置钳制（181 断言，含 C1 UI 字号/时长、C2 端口校验、抓屏超时钳制、no_window/follow_ui 默认值、`resolveIntraThreads` 归一、`ai.provider` 废弃静默忽略与 `online_api_model` round-trip） |
| `ctc_decode_test` | EXE | `core/ctc_decode.hpp` | CTC 解码（blank/重复合并/置信度均值/连续重复字符，18 断言） |
| `refine_crop_test` | EXE | `core/refine_crop.hpp` | refine 放大裁剪矩形几何（11 断言） |
| `enhance_crop_test` | EXE | `engines/onnx/enhance_crop.hpp` | 低置信块增强预处理（8 断言，依赖 OpenCV） |
| `cli_utils_test` | EXE | `core/cli_utils.cpp` | JSON 转义/路径解析（20 断言，P2-6） |
| `http_util_test` | EXE | `http/http_util.cpp` | HTTP 纯函数工具集（115 断言，T2：base64/头解析/令牌/请求解析/CORS + S2 base64 阈值 + C3 JSON 字面量校验） |
| `json_extract_test` | EXE | `core/json_extract.cpp` | 引擎 JSON 字段提取（52 断言，M1 收敛 + box 外接矩形修复） |
| `session_json_test` | EXE | `core/session.cpp` | JSON 序列化字段与 has_confidence 语义 + 引擎名表一致性（44 断言，P2-6/D1） |
| `screen_grab_test` | EXE | `core/screen_grab/screen_grab.cpp` | 无头抓屏（58 断言：clampRect 14 / regionToBmp 26 / findWindowRect 3 / grabFullScreen 3 / grabScreenRegion 12；实机用例无桌面会话时 SKIP 不计失败） |
| `settings_input_test` | EXE | `config/app_config.cpp` | 设置页数值输入解析/钳制纯函数 `applyClampedInput`（悬垂引用闪退修复回归；31 断言） |
| `instance_control_test` | EXE | `app/instance_control.cpp` | 单实例判定路径（无互斥体 / 交信号接管 / 枚举窗口 / 事件语义；判定路径内联于测试、纯 Win32；19 断言） |
| `status_layout_test` | EXE | `app/ui/status_layout.hpp` | 状态行布局纯函数：`statusFontSize` / `scrollHeightFor` / `estimateTextWidth` / `truncateToWidth`（32 断言） |
| `compat_layer_test` | EXE | `http/compat_layer.cpp` | Umi-OCR / OpenAI 对外契约：data URI 剥前缀、base64 提取、JSON 字段名/类型/状态码（74 断言） |
| `settings_nav_tier_test` | EXE | `app/ui/settings_nav_tier.hpp` | 设置标签带三档纯函数：档位边界 / 标签宽钳制 / 图标开关 / 行数断点 / 脚注位置（21 断言） |
| `capture_cancel_test` | EXE | `app/screen_capture.cpp` | 截图取消逻辑（2 场景；交互测试，不入 tests 聚合，手动跑；3 个交互测试共用 `ocr_qf_add_interactive_test`，2026-12-16 补链 `ocr_qf_screen_grab` 修 LNK2019） |
| `capture_test` / `capture_phys_test` | EXE | `app/` | 截图管线独立测试（交互，不入 tests 聚合，手动跑） |
| `make_lowcontrast_img` | EXE | `tools/make_lowcontrast_img.cpp` | 低对比度测试图生成（`rec.enhance` 端到端验证用） |
| `tests` | 聚合目标 | 18 个单元测试可执行文件（`tests/unit/`） | `add_custom_target(tests DEPENDS ...)`，一次编译全部单测（只管编译，运行交给 `ctest`）。CI 与本地共用 |

> **GUI 构建开关 `OCRQF_BUILD_GUI`**（默认 `ON`）：`OCR_qf` 是全项目**唯一**依赖 EUI-NEO 的目标，但 `find_package` 在 configure 阶段即生效——SDK 缺失时整个工程无法配置。开关为 `OFF` 时跳过 `find_package` 与整个 GUI 目标块，只构建 `core` + `engines` 相关的 cli/http/dll/bench/18 个测试；为 `ON` 却找不到 SDK 时按 `REQUIRED` **显式失败**（静默跳过会产出「没有 GUI 的可执行文件」，更难排查）。CI runner 上拿不到私有 SDK，故传 `-DOCRQF_BUILD_GUI=OFF`——**代价是 GUI 代码不参与 CI 回归**，`app/` 下的编译错误须靠本地构建发现。

> 所有目标均带 `/utf-8`（中文字面量编码）与 `NOMINMAX`（避免 `min/max` 宏冲突）。GUI 目标额外 `/MD`（对齐 EUI-NEO 静态库的 MD_DynamicRelease）。**全部目标启用 `/W4` 高警告等级**（P2-1），第三方头经 `/external:I` 抑制、`clipper.cpp` 单独禁用 C4828/C4456。CI 对全量编译做警告门禁（自有代码警告数 > 0 即失败）。构建方式见 [`USAGE_GUIDE.md`](USAGE_GUIDE.md) §8，测试与 CI 见 [`TESTING.md`](TESTING.md) §3。
