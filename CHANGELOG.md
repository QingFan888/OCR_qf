# 变更日志

本项目遵循 [语义化版本](https://semver.org/)：`MAJOR.MINOR.PATCH`。

## [v1.0.6] - 2026-12-13

### 新增

- **无边框窗口 + 自绘标题栏（路 1，2026-12-10）**（`app/main.cpp`）：
  - **背景**：SDK v0.6.7 的 `decorated` 是 **app 级全局**配置（`DslAppConfig`），子窗口 `DslWindowConfig` 无 per-window 开关；且 `app_main.cpp` 的 `createManagedWindow` 构造 `WindowCreateRequest` 时根本不设 `decorated`（取默认 `true`），子窗口创建出来始终带原生标题栏。要让设置窗口也无边框，必须绕过 SDK。
  - **实现（零 SDK 改动）**：主窗口 `cfg.decorated(false)`（SDK 原生支持）；设置子窗口照常 `openWindow` 创建（带原生标题栏），compose 首帧用 `FindWindowW` 拿 HWND 后 `SetWindowLongPtr` 剥掉 `WS_CAPTION/WS_THICKFRAME/WS_MINIMIZEBOX/WS_MAXIMIZEBOX/WS_SYSMENU`——标准 Win32 操作，GLFW 只管消息泵、不锁样式。
  - **自绘标题栏**：主窗口与设置窗口各加一条 36px 标题栏（stack 叠层：底色 + 拖拽区 + 品牌/标题 + 按钮）。**拖拽**用经典 Win32 hack——`ReleaseCapture + SendMessage(WM_NCLBUTTONDOWN, HTCAPTION)`（SDK 的 `beginWindowMove` 在 Windows 无实现，只 X11/Wayland）。
  - **关闭语义**：主窗口关闭按钮 → **隐藏到托盘**（用户决策；`ShowWindow(SW_HIDE)`，绕开 SDK 的 `hiddenToTray` 状态机，托盘「显示」走 Win32 `ShowWindow(SW_SHOW)` 恢复，不依赖 `restoreWindowFromTray`）；`tray_on_close` 关闭时退回 `PostMessage(WM_CLOSE)` 走正常退出。设置窗口关闭按钮 → `PostMessage(WM_CLOSE)` 关窗 + **复位 `g_settingsOpen`**（解决原型阶段「关窗后无法再弹窗」的单例局限）。主窗口另加最小化按钮（`ShowWindow(SW_MINIMIZE)`）。
  - **已知局限（如实记录）**：① 设置窗口从「创建」到「剥样式」之间可能有一帧带原生标题栏的闪烁（compose 首帧即剥，实测间隔极短）；② **边缘拖拽缩放未实现**（用户确认本次不做）——无边框后窗口边缘无 resize 热区，窗口尺寸固定，后续可补 `WM_NCHITTEST` 子类化。
  - **验证**：ninja 全量构建通过、ctest 19/19；GUI 冒烟启动正常（PID 46728，无崩溃）。
- **设置窗口原型：设置从主窗口内切页改为独立子窗口（方案 C，最小验证）**（`app/main.cpp`、`app/ui/ui_state.{hpp,cpp}`）：
  - **架构**：AppState 所有权从「主窗口 `Ui::StateStore` 托管成员」提升为「应用级全局单例 `g_appState`」，主窗口与设置窗口 compose 共享同一实例——配置零同步、零副本；写回调捕获的指针进程级稳定（无悬垂）。新增幂等 `ensureConfigLoaded()`，主/设置窗口谁先 compose 谁加载，消除启动顺序依赖。
  - **设置窗口**：侧边栏「设置」按钮由「切页」（`currentTab=1`）改为 `app::openWindow` 弹出独立子窗口（`pageId=settings_window`，`logicalWindowSize(760,560)` 继承 uiScale，**非模态** `modal(false)` 可边改设置边看识别页）。子窗口 compose 复用 `renderSettingsPage`，主题/字号/样式与主窗口同一套。
  - **单例**：`g_settingsOpen` 标志防重复弹出。**关窗保存**：设置页 onChange 本就走 `saveConfig`（立即）/`requestConfigSave`（防抖）落盘，点 X 关窗时磁盘 config.ini 已是最新值，无需额外动作。
  - **原型局限（如实记录）**：SDK v0.6.7 未暴露「子窗口已关闭」的应用层回调（`DslWindowConfig` 仅有 `onKeyEvent`，无 onClose/句柄查询），故无法在关窗瞬间自动复位 `g_settingsOpen`——**点 X 关窗后再点「设置」不会重新弹窗，需重启应用**。原型先验证「弹窗 + 共享状态 + 关窗落盘」三件事；精确关窗语义待 SDK 提供 onClose 后补。
  - **验证**：ninja 全量构建通过、ctest 19/19；GUI 冒烟启动正常（无崩溃）。
- **`rec.arena_limit_mb` 默认值 0 → 2048**（`config/app_config.hpp`、`config.example.ini`、`README.md`、`docs/USAGE_GUIDE.md`、`docs/ARCHITECTURE.md`、`app/validate_config_test.cpp`）：
  - **动机**：该键 2026-12-10 新增时默认 0（关闭上界，保持旧行为），但 `limit=0` 意味着用户拿到的是「mem_pattern arena 按历史最大输入形状扩容驻留、单次大截图把私有字节撑到数 GB 且不回落」的旧行为（实测 15GB）。GUI 设置页又没有该键的输入项，用户改不了只能手编 config.ini——打包发布若漏带这行，等于修复白做。
  - **变更**：`AppConfig::rec_arena_limit_mb` 默认值改为 `2048`；`config.example.ini` 示例值同步；README / USAGE_GUIDE / ARCHITECTURE 三处配置表同步「默认 2048，0=关闭上界恢复旧行为（不推荐）」。
  - **兼容性**：`loadConfig` 的「键缺失→保持默认」语义不变，旧 config.ini（无此键）自动获得 2048；显式写 `rec.arena_limit_mb=0` 仍按文件值解析（用户主动关闭上界的通道保留）。validate_config_test case21 补 21r（默认 2048）断言，21i/21j/21k 同步覆盖。
  - **实测依据**（bench `--mem --keepalive`，复刻 GUI 常驻路径）：2048 上限下引擎常驻 ~35MB 私有字节 / ~50MB 工作集，且不随图大小增长（小图 / 1920x1080 / 2559x1425 三种尺寸均 ~35MB）；识别瞬时峰值由 det 分块中间张量决定（1080p ~690MB、2559x1425 ~907MB），识别完回落。2GB 上限对正常截图场景足够宽松，不影响性能。
  - **设置页输入项**（`app/ui/ui_settings_page.cpp`）：「引擎路径」卡 ORT 会话选项区新增「内存 arena 上限 MB（0=关）」输入框（元素 ID `set_arena_limit`，placeholder `2048`），与推理线程数/扩展图优化并列；钳制走 `clampArenaLimitMb`（0=关闭上界，正数钳 256~16384，与 loadConfig 共用实现），非法输入不写入；需重启引擎生效（与同区两项一致）。
- **识别配置卡：AI 快捷配置 + 按钮语义化 + 语言并排（方案 A）**（`app/ui/ui_recognize_page.cpp`、`app/ui/ui_state.{hpp,cpp}`、`docs/USAGE_GUIDE.md`）：
  - **AI 快捷配置区（新增，可折叠）**：识别页「识别配置与操作」卡新增「── AI 快捷配置 ──」折叠区——**服务商分段（六家：Ollama / OpenAI / DeepSeek / Kimi / Zhipu / 自定义）**，选中即自动回填 AI API URL + 推荐模型名（如 Ollama → `http://127.0.0.1:11434/v1/chat/completions` + `qwen2.5-vl`），免手抄；**URL / Key / 模型名输入框**写回 `live.cfg` 同一组字段（`ai_api_url` / `ai_api_key` / `ai_model`），与设置页 AI 卡互通；**Key 密码回显**（`components::input.password(true)`，SDK 自带显示/隐藏切换）。当前服务商由 URL 反推（命中预设端点 → 该家；空 → Ollama；其余 → 自定义），不持久化选中索引。折叠状态存 `AppState::collapseAiQuick`（默认展开，清空结果不重置）。
  - **按钮语义化 + 一行三列**：三个输入源按钮文案由「截图 / 粘贴 / 粘贴」改为「**截图 / 粘贴图片 / 粘贴文本**」（消除两个「粘贴」的歧义），布局从纵向堆叠改为一行三列等宽（卡片更紧凑，与结果卡按钮行风格统一）。
  - **源/目标语言并排**：两个输入框从纵向堆叠改为一行两列（卡片更矮、减少滚动）。
  - **影响面**：仅 GUI 识别页配置卡渲染与 `AppState` 新增字段；识别逻辑、引擎层、CLI/HTTP/DLL 未触及。ctest 19/19 通过。
- **识别结果窗口：图文对照预览 + 轻量编辑**（`app/ui/ui_flow_work.cpp`、`app/ui/ui_state.{hpp,cpp}`、`app/ui/ui_recognize_page.cpp`、`docs/USAGE_GUIDE.md`）：
  - **图文对照双栏（方案 B）**：结果卡重构为「左图右文」——宽屏（inW ≥ 620）左栏原图预览（40% 宽）+ 右栏结果（60% 宽）；窄屏自动回退为上下堆叠（预览在上）。**原图保存**：doWork 识别前把输入图（BMP/剪贴板图）imencode 成 PNG 存临时目录（`%TEMP%/ocr_qf_last_shot_<tick>.png` 序号文件名，写前删旧原图、恒留一张——2026-12-13 修复第二次截图预览停留第一张），渲染层经 `ui.image` 文件源显示（`fit=Contain` 保持纵横比）。
  - **bbox 叠加渲染**：按原图宽高与预览容器尺寸换算（Contain 公式），**问题块黄框、AI 复核块蓝框、选中块加粗**；正常块默认不画框（避免糊成一片）。点击框可高亮对应原文段（`selectedBlockIdx` 联动）。
  - **缩放交互**：预览区下方「− / + / 适应 / 复位」按钮 + 尺寸提示（`2559x1425 · 125%`）；缩放范围 0.5~4.0，以容器中心为锚点。缩放值为会话级（不持久化，重启回 1.0）。
  - **图文联动**：点击原文问题段 → 左图对应 bbox 高亮加粗；再次点击取消。点图上 bbox 同样联动。
  - **轻量编辑（方案 C 吸收）**：按钮行新增「编辑」按钮——进入后原文区切换为可编辑 multiline 输入框（`editedText` 独立缓冲，避免每帧被 originalText 回写覆盖）；有修正时「复制OCR内容」按钮自动变「**复制修正版**」并复制 `editedText`。机读文本与人工修正分开存储，不静默覆盖。
  - **清空语义**：清空结果时 `selectedBlockIdx`/`editMode`/`editedText`/`hasEdits` 归零，但 `shotPath` 保留（清空只抹结果，原图预览仍可用，用户可对照图片重新识别）。
  - **影响面**：仅 GUI 结果卡渲染与 doWork 的原图保存；识别逻辑、引擎层、CLI/HTTP/DLL 未触及。ctest 19/19 通过。
- **性能指标卡：详细指标折叠区（L2 引擎层 + L3 AI 明细层）**（`app/ui/ui_flow_work.cpp`、`app/ui/ui_state.{hpp,cpp}`、`app/ui/ui_recognize_page.cpp`、`core/ocr_engine.hpp`、`engines/onnx/ort_engine.{hpp,cpp}`、`engines/ai/ai_engine.{hpp,cpp}`、`CMakeLists.txt`）：
  - **L1 主层收敛**：性能卡默认只显示 5 个高频磁贴（总耗时 / OCR 或 AI 识别 / AI 复核 / 翻译 / 可信度），低频指标移入折叠区。
  - **L2 引擎层（折叠区，有值才显示）**：新增「**二次识别**」磁贴（`rec.refine` 耗时从 `ocrMs` 拆出——`IOcrEngine::lastRefineMs()` 虚接口，onnx 引擎在 recognize 内部计时写入，doWork 读回；其他引擎默认 0）、「**内存峰值**」磁贴（识别阶段增量峰值 MB，`GetProcessMemoryInfo` 私有字节采样，与 bench `--mem` 同口径；文本输入路径无识别段不显示）；引擎启动/引擎关闭磁贴改为**有值才显示**（常驻复用后 ≈0，不再恒占磁贴位）。
  - **L3 AI 明细层（折叠区，仅复核触发时显示）**：新增三行文本——块数统计（候选/裁块/替换/变更）、三段耗时（裁块/HTTP/解析）、裁块图片字节量。「**变更**」是复核真实产出：替换块中 AI 文本与 onnx 原文不一致的块数（AI 只是抄写原文则复核是纯开销）；「**裁块**」是实际编码进请求的块数（≤候选数，裁块失败会少）。HTTP 段耗时由 `AIEngine::recognizeRegions` 新增的可选 `RegionStats` 参数回填（连接+发送+服务端推理+接收全段，失败路径同样回填已发生的量）。
  - **折叠交互**：复用原文/译文折叠的既有模式（标签行「── 详细指标 ──」+ 展开/折叠按钮），折叠状态存 `AppState::collapseMetrics`（默认折叠）；清空结果**不重置**该折叠状态（折叠是用户阅读偏好，与结果内容无关，区别于 collapseOrig/Trans）。
  - **影响面**：仅 GUI 性能卡渲染与 `doWork` 计时；复核逻辑本身、CLI/HTTP/DLL 未触及。`IOcrEngine` 新增 `lastRefineMs()` 默认实现，既有引擎零感知。ctest 19/19 通过。
- **性能指标卡：AI 耗时磁贴与条件显隐（L1）**（`app/ui/ui_flow_work.cpp`、`app/ui/ui_state.{hpp,cpp}`、`app/ui/ui_recognize_page.cpp`、`docs/USAGE_GUIDE.md`）：
  - **主引擎标签自适应**：`engine=AI` 时整图识别即 AI 网络请求，主识别磁贴标签由「OCR 耗时」自动变「**AI 识别**」（消除语义错位）；onnx 引擎下保持「OCR 耗时」。
  - **AI 复核磁贴（新增）**：onnx 引擎下低置信块 AI 复核**实际执行过**（`aiRefineMs>0`，覆盖筛块→裁块编码→HTTP 请求→解析全段，含失败路径）时新增磁贴，标签带「候选/替换」块数（如「AI 复核 3/2 块」），数值为复核段耗时。复核未触发（开关关 / 无低置信块 / 跳过）时磁贴不出现——避免「0 ms」误导。`AppState`/`RenderState` 新增 `aiRefineMs` / `aiCandidateCount` 字段，清空按钮一并归零。
  - **翻译磁贴条件显隐**：未启用翻译（`enable_translate=0`）时翻译磁贴隐藏（此前恒显示 0 ms）。
  - **影响面**：仅 GUI 性能卡渲染与 `doWork` 计时；复核逻辑、引擎层、CLI/HTTP/DLL 未触及。ctest 19/19 通过。

### 修复

- **托盘「显示」与单击图标无法恢复隐藏到托盘的主窗口**（`app/tray.cpp`、`app/ui/ui_clipboard.cpp`）：用户实测反馈——点标题栏「X」把窗口藏进托盘后，托盘右键菜单「显示」与单击托盘图标均无反应。根因：托盘点击置位的 `showRequested` 标志只在 compose 里消费，而 compose 重跑依赖 `requestUpdate()`；刷新线程此前只轮询「重启 / 退出」两个 peek 标志，**漏了「显示」**——主窗口隐藏后托盘点击无人驱动刷新帧，标志永远无人消费。修法（与 restart/exit 同款窥探模式）：`tray.cpp` 新增 `eui_tray_peek_show_requested()`（只读窥探，消费分离避免刷新线程误吞标志），刷新线程轮询条件补上它，命中即驱动一帧，由 compose 既有消费段 `ShowWindow(SW_SHOW)` 恢复窗口。ninja 构建通过、ctest 19/19。
- **识别结果窗口：小图时缩放行尺寸提示越框（跑到右栏）**（`app/ui/ui_recognize_page.cpp`）：用户截图反馈——图片尺寸较小（如 655x257）时，缩放按钮行尾部的尺寸提示文字「655x257」超出左栏底板宽度、画到右栏区域。根因：四个按钮（40+40+52+52）+ 4 个间隙（6px）+ 提示文字的总固有宽超过左栏可用宽，而 Row 子项默认不收缩（flexShrink=0），溢出部分直接渲染到父框外。修法（与 `renderResultActions` 按钮自适应宽度同一思路）：按文案估算提示文字固有宽（ASCII 0.55em 口径，按最长串「%dx%d · 1000%」估），总宽放得下 → 按钮保持原宽、提示完整；放不下 → 四个按钮**等比压缩**（下限 32px，保证 −/+/两字文案可读），剩余空间仍不足时提示文字 `maxWidth + Ellipsis` 收敛——整行永不越框。
- **识别结果窗口：拉宽窗口出现大片空白 + 预览缩放图片不随选框变化**（`app/main.cpp`、`app/ui/ui_recognize_page.cpp`）：用户实测反馈两处。
  - **问题 1（窗口拉宽后内容不跟随）**：主区滚动区宽度此前被 `contentMaxW = 820` 锁死——窗口拉宽后 `mainW` 增大但 `scrollW` 不增长，卡片内容停留在 820 宽，右侧出现大片空白（截图 1/2/3 的识别/设置/外部入口页均如此）。现去掉固定限宽，滚动区 = 主区可用宽（`mainW - 2*MAIN_PAD`），内容随窗口尺寸自适应填充；窄屏保底 320 宽与 `mainW` 推导口径一致（`minWindowSize 520` 已挡住大部分场景，此处兜底防极窄窗口内容宽变负）。
  - **问题 2（预览缩放只有选框变化）**：`ui.image` 此前用 `fill(容器)` + `fit=Contain`——SDK 在**整个容器**内按原图宽高比自动居中缩放，缩放倍率 `previewScale` 只作用于 `computePreviewRect` 算出的 bbox 显示矩形，图片尺寸/位置与缩放完全脱节，表现为「只有选框变化、图片本身不动」。现改为图片**显式定位**到 bbox 显示矩形（`.position(pr.x, pr.y).size(pr.w, pr.h)`）并 `fit=Stretch` 拉伸到该矩形：显示矩形与原图同宽高比（Contain 保持比例），Stretch 拉伸不变形；bbox 叠加框本就用同一 `pr` 换算，图片与选框天然同步缩放。放大超出容器部分仍由 `clip(true)` 裁剪。
  - **影响面**：仅 GUI 主区布局与结果卡预览渲染；识别逻辑、引擎层、CLI/HTTP/DLL 未触及。ninja 构建通过、ctest 19/19。
- **识别结果窗口：方案 A 布局重构——横幅通栏、底板等高收缩、按钮自适应宽度**（`app/ui/ui_recognize_page.cpp`）：用户实测反馈「警示横幅把内容挤下去了，不对称」，结合截图与主流产品（Umi-OCR 等）调研确认根因是布局模型问题——横幅塞在右栏内部挤压内容、双栏无统一基准。按方案 A 重构：
  - **横幅提为卡片顶部通栏**：警示/AI 复核横幅从右栏内部移到双栏之上，横跨全宽（`inW`），左右对称、不再挤压任何一栏；单栏路径同样通栏。
  - **双栏底板随内容收缩 + 与右栏等高**：EUI-NEO 布局引擎只有 START/CENTER/END 三档对齐、无 STRETCH，双栏无法声明式等高，改为「先量右栏内容高度（按钮行 + 原文区 + 译文区，文本换行按 `bannerHeightFor` 同一套规则估算），再把左栏底板显式设为 `max(底板内容高, 右栏高)`」。同时图片容器高随实际显示高收缩（`fit=Contain` 显示高 = `min(容器高, 容器宽/宽高比)`，扁图时容器收到显示高、下方空白消失）——底板高度推算与容器收缩共用同一公式，bbox 换算改在收缩之后进行（先收缩再换算，否则 bbox 按收缩前的容器高定位会整体错位）。
  - **按钮自适应宽度**：四按钮行原为等宽 `quadW`，窄栏（双栏右栏 ~280px）时文字被截断（「复...」）。改为按文案长度估算固有宽（CJK 按 1em、ASCII 按 0.55em 累计，与横幅估算同口径）：估算总宽 ≤ 可用宽时按各自估算宽渲染（文案完整）；超出时退化为等宽 `quadW`（文字按 `maxLines(1)+Ellipsis` 收敛）。
  - **影响面**：仅 GUI 结果卡渲染；识别逻辑、引擎层、CLI/HTTP/DLL 未触及。ninja 构建通过、ctest 19/19。
- **识别结果窗口：双栏视觉不分、bbox 白底填充、警示横幅字号溢出**（`app/ui/ui_recognize_page.cpp`）：用户实测反馈三处，均为图文对照双栏（上一版新增）落地后的表现问题。
  - **问题 1（双栏连成一片）**：左右两栏都是透明背景、中间只有 12px 透明间隙，视觉上是一整块，看不出「图片区」与「文本区」的分界。现给左栏加**预览面板底板**——`surfaceHover` 填色 + `border` 1px 勾边 + 10px 圆角，与卡片本体（`surface`）形成明度差；底板内缩 9px（`kPaneInset`）形成「卡中卡」的凹陷区。实现上用 `stack` 叠底板与内容（`column` 会让二者纵向排列，与 `addCard` 里 stack/col 的同类说明一致）。**顺带修**：图片容器补 `clip(true)`——手动放大（`previewScale>1`）时图片会超出容器，此前会盖到栏头与缩放按钮行上。
  - **问题 2（bbox 框内白色不透明）**：`ui.rect` 图元的 `color` 默认值是**不透明白** `{1,1,1,1}`（`core/dsl.h` 的 `Element::color`），此前只设了 `.border()` 未设 `.color()`，导致每个 bbox 框内被白色实心块盖住图像——黄框实际渲染成「白底黄边」。现显式 `.color(theme::color(0,0,0,0))` 给透明填充，只留描边。
  - **问题 3（警示横幅突出到框外）**：「部分行可信度较低……」与「已用 AI 复核 N 个低置信块……」两条横幅的高度**硬编码 34px**，但文字按 `scaledFont` 随 `ui.font_size` 缩放——字号 40（设置页上限）时文字行高 ≈ 48px（SDK `runtime_render.h` 的 `effectiveLineHeight = fontSize * 1.2f`），34px 容器装不下，文字从色块上下溢出；且 `wrap(true)` 未配显式 `maxWidth`，长文本还会横向冲出色块。现新增 `bannerHeightFor()`：按可用宽度**估算行数 × 行高 + 上下内边距**推算高度（CJK 按 1em、ASCII 按 0.55em 累计宽度；UTF-8 后续字节跳过，避免一个汉字算成 3 字宽），文字补 `maxWidth(inW - 2*kBannerPadH)` 限宽。**同源修复**：编辑模式提示文案（`txt_edit_hint`）此前也是裸 `text + wrap` 无限宽，一并走 `renderEditHint()` 按行估算高度。
  - **影响面**：仅 GUI 结果卡渲染；识别逻辑、引擎层、CLI/HTTP/DLL 未触及。ninja 构建通过、ctest 19/19。
- **低置信块 AI 复核：未生效场景补全用户提示**（`app/ui/ui_flow_work.cpp`、`app/ui/ui_settings_page.cpp`、`README.md`、`docs/USAGE_GUIDE.md`、`config.example.ini`）：
  - **问题 1（静默跳过）**：开关开（`ai.refine_enabled=1`）但 `ai.api_url` 未配置时，编排层门槛 `!cfg.ai_api_url.empty()` 不成立，整段复核**静默跳过、零提示**——用户以为复核在跑，实际被绕过；且设置页提示只写在 tooltip 里，识别时看不到。现拆成「onnx 引擎」与「URL 已配」两级门槛：前者不满足照常跳过（AI 引擎场景无复核语义）；后者不满足时记跳过原因，状态栏追加「**AI 复核已开启但未配置 AI 地址，已跳过**」，并写 diag 日志。
  - **问题 2（失败提示被覆盖）**：复核失败时原实现在复核段内 `status += " | AI 复核失败: ..."`，但下方 `status = "完成 | ..."` **整体重新赋值**，失败原因被丢弃——用户同样零提示（且 diag 默认关，日志也查不到）。现改为存独立变量 `aiFailMsg`，在最终状态行构造后统一追加，与跳过提示（`aiSkipReason`）同组处理；二者语义互斥（失败=请求已发出，跳过=根本没发），拼接顺序仅为确定性。
  - **设置页就地提醒**：「AI 识别」卡内，开关开 + URL 空时渲染警示色黄字「⚠ 已开启 AI 复核，但未配置上方 AI API URL，复核不会生效」（`style.warn` 主题导出色，明暗主题自适应；读 `live.cfg` 实时值，最多延迟一个刷新周期 500ms）。配置时就发现，不用等识别。
  - **影响面**：仅 GUI 编排层与设置页渲染；复核逻辑本身、引擎层、CLI/HTTP/DLL 均未触及。成功路径（「AI 复核 N 块」+ 蓝色横幅）不变。
- **主窗口与设置窗口默认位置固定在屏幕左上角**（`app/main.cpp`）：用户反馈——主窗口与设置窗口都固定显示在屏幕左上角 (0,0)，不符合桌面软件惯例。根因：SDK 的 GLFW 版 `createWindow`（`window_backend.cpp:540`）只调 `glfwCreateWindow(w,h,title,nullptr,share)`，**完全忽略** `WindowCreateRequest.x/y/positionSet`（与 SDL 版行为不同）；子窗口 `DslWindowRequest` 连位置字段都没有；SDK 未暴露任何「设置窗口位置」的公开 API。修法（零 SDK 改动，应用层 Win32）：
  - **定位策略**：主窗口与设置窗口均定位到「**工作区**（`GetMonitorInfo(rcWork)`，自动排除任务栏）水平居中、垂直偏上 1/3 处」——与 Windows「让窗口落在可用区域」的直觉一致；内容重心偏上（本窗口内容本就上密下疏）。多显示器时取主窗口所在屏的工作区（`MonitorFromWindow`），主窗口不可用则用主屏。
  - **主窗口**：compose 首帧（窗口已创建、`GetWindowRect` 可用）用 `centerWindowInWorkArea()` 定位一次；`g_mainWindowPlaced` 标记保证只定位一次，之后尊重用户拖动/系统重排。
  - **设置窗口**：同样工作区居中，`parent` 仅用于多显示器确定取哪块屏。**关键修复**：旧实现用 `static lastW/lastH` 做「连续两帧尺寸一致才定位」的稳定判定，且关闭时不复位——第二次打开新窗口时首帧逻辑尺寸（760×560）与残留物理尺寸（776×599）不一致，且窗口此后尺寸稳定，「两帧一致」条件永不满足 → 定位代码永不执行 → 窗口停在 (0,0)。现改为**窗口句柄身份**判定：每帧检测设置窗口句柄，发现是新句柄（新开的窗口）即重置 `placed` 并立即定位；同一窗口生命周期内只定位一次。
  - **影响面**：仅 GUI 窗口定位；识别逻辑、引擎层、CLI/HTTP/DLL 未触及。验证：主窗口 (830,277) 900×560、设置窗口 (892,264) 776×599 均精确匹配工作区居中公式；拖动后位置保持不被拉回。
- **设置窗口「第一次点击不显示、关闭后第二次才显示」竞态**（`app/main.cpp`）：用户反馈——第一次点侧边栏「设置」原本该显示的框不显示，关闭后第二次点击才显示。根因：设置窗口单例用 `g_settingsOpen` 标志，且只在自绘关闭按钮 `onClick` 里复位；但 `PostMessage(WM_CLOSE)` 是**异步**的，标志复位时窗口句柄还没被 SDK `pruneClosedWindows` 销毁（要等下一帧事件泵）。「标志已复位、窗口仍残留」的窗口期内再点「设置」，`openWindow` 提交的新请求撞上残留窗口 → 新窗口内容/边框渲染异常。修法：**彻底移除 `g_settingsOpen` 标志**，单例完全以窗口句柄实时探测为准——新增 `isWindowAlive(HWND)`（纯 Win32 `IsWindow()` 判定）与 `settingsWindowAlive()`（`findWindowByTitle` + `isWindowAlive`）；`openSettingsWindow()` 改为窗口存活则跳过、句柄不存在才放行创建；关闭按钮 `onClick` 不再复位标志（复位职责交给句柄探测，天然同步）。**关键教训**：GLFW 公共 API 只有 `glfwGetWin32Window`（`GLFWwindow*→HWND`），**没有反向查询**——应用层无法经 GLFW 读 `shouldClose`，必须用纯 Win32 判定。
- **程序出现错误后点击「设置」按钮设置窗口不再弹出**（`app/main.cpp`）：用户反馈——程序出错后点「设置」再也弹不出窗口。根因：单例判据完全依赖「物理句柄实时探测」，但窗口从「用户点关闭」到「SDK `pruneClosedWindows` 真正销毁」之间存在异步窗口期；若程序此时出错（主循环停止推进/异常），销毁永远不会发生，残留句柄让单例探测永久判定「已存活」→ 此后每次点「设置」都静默跳过。修法：点击自绘关闭按钮的那一刻即置位 `g_settingsCloseRequested` 标记，单例探测升级为「物理存活 **且** 未标记逻辑关闭」——逻辑关闭立即生效，不再等待物理销毁；标记只在窗口确认创建（compose 首帧）后复位，避免误伤重开。
- **设置窗口「关闭后重开又冒出系统标题栏」**（`app/main.cpp`）：用户反馈——关闭设置窗口后重新打开，原生系统标题栏又出现了。根因：旧实现在剥样式处放了 `static bool frameStripped`，首次剥样式成功即置真且**永不复位**；该静态量是进程级的，与窗口实例无关——用户关掉设置窗口后下次点「设置」会创建**全新的** GLFW 窗口（带原生标题栏），而静态标记仍为 true → 剥样式分支被整个跳过 → 系统「—□×」标题栏与 compose 自绘标题栏上下叠加显示。修法：改为每帧无条件探测——`stripWindowFrame` 内部先 `GetWindowLongPtr` 比对，样式已是目标值就直接返回 false，不做任何系统调用副作用。「已剥好」时每帧只是一次 `GetWindowLongPtr` + 位比较，开销可忽略，换来对任意窗口实例（首开/重开/未来多开）都成立。
- **裸 `FindWindowW` 命中其它进程同名窗口导致设置窗口永远弹不出**（`app/main.cpp`）：实测 Windows「设置」应用的宿主进程 `ApplicationFrameHost.exe` 主窗口标题恰为「设置」，裸 `::FindWindowW(nullptr, L"设置")` 全局匹配会命中它 → 设置窗口单例探测永久误判「已打开」→ 点侧边栏「设置」再也弹不出窗口。修法：改用 `EnumWindows` 回调，逐窗口取所属进程 ID，只保留与当前进程相同且标题完全相等的窗口。主窗口 "OCR QF" 与设置窗口「设置」都在本进程内，进程过滤后标题唯一性恢复成立。
- **侧栏品牌区与标题栏重复（用户反馈）**（`app/main.cpp`）：侧栏顶部的放大镜图标 + "OCR QF" 与自绘标题栏 `titlebar.brand` 同一组重复显示。按用户指示只留标题栏一份——删除侧栏 `sidebar.brand` 整行（图标 + 标题，含窄屏只留图标的变体）；副标题「识别 · 翻译工作台」与三个导航按钮不受影响。影响面：仅 GUI 侧栏布局；识别逻辑、引擎层、CLI/HTTP/DLL 未触及。

### 新增

- **无边框窗口边缘缩放支持（方案 B：样式恢复 + WM_NCHITTEST 命中测试）**（`app/main.cpp`）：用户反馈——当前程序无法调整窗口大小。根因（实测确认）：主窗口 `cfg.decorated(false)` 后，GLFW 创建出的窗口样式为 `WS_POPUP | WS_MINIMIZEBOX | WS_SYSMENU`——**无 `WS_THICKFRAME`**（可缩放边框），也没有任何补回机制，故窗口完全无法调整大小；设置窗口同理（`stripWindowFrame` 主动剥掉了 `WS_THICKFRAME`）。SDK 的 GLFW 后端未暴露缩放相关 API。方案选型（调研结论）：
  - **方案 A（系统原生非客户区）**：保留 `WS_THICKFRAME` + `WS_CAPTION`，缩放/光标/贴靠全交系统。与「完全无边框」视觉冲突，弃用。
  - **方案 B（样式恢复 + WM_NCHITTEST）**：补回 `WS_THICKFRAME` + 子类化 WndProc 拦截 `WM_NCHITTEST`，边缘返回 `HTLEFT/HTRIGHT/...`。**采用**——业界无边框窗口通用做法（Electron/Tauri 底层同此），缩放手感原生、代码量小。
  - **方案 C（自绘边缘手动计算）**：EUI `onDrag` 仅左键、无修饰键，能力受限且工作量大，弃用。
  - **方案 D（跨框架封装）**：Electron/Tauri/Wails 与当前 C++ + EUI-NEO 栈不兼容，弃用。
  - **实现（零 SDK 改动）**：新增文件级常量 `kTitleBarH = 36.0f`（标题栏高度，compose 布局与命中测试共用，单一来源）与 `kResizeBorderPx = 8`（边缘缩放命中宽度，物理像素）。新增 `resizeWndProc`：子类化 WndProc，拦截 `WM_NCHITTEST`——四边 8px 内返回对应 `HT*` 码；顶部 36px 留给自绘标题栏（走 EUI `onPress` → `beginTitleBarDrag` → `HTCAPTION`）；最大化/最小化态禁用边缘缩放。新增 `enableBorderlessResize(HWND)`：`SetWindowLongPtr` 补回 `WS_THICKFRAME`（**不加 `WS_CAPTION`**，避免改变窗口 rect 布局）+ `GWLP_WNDPROC` 子类化（按 HWND 幂等挂载，`g_subclassList` 记录原 WndProc）。主窗口 compose 每帧探测（幂等）；设置窗口 compose 在 `stripWindowFrame` **之后**补回样式（顺序不可颠倒）。
  - **关键设计决策**：① 只恢复 `WS_THICKFRAME` 不加 `WS_CAPTION`——GLFW 创建窗口时按「有标题栏」预留了边框空间，若再加 `WS_CAPTION` 会改变窗口 rect 布局（标题栏高度被计入），破坏自绘标题栏与内容的贴合；② 命中测试避开顶部 36px——该区域留给自绘标题栏，避免 WndProc 与 EUI 指针事件两套系统抢同一片区域；③ 幂等挂载——按 HWND 记录已子类化窗口，同一窗口只挂一次，窗口销毁后句柄不再被命中，重开的新句柄会重新挂载。
  - **影响面**：仅 GUI 窗口样式与消息处理；识别逻辑、引擎层、CLI/HTTP/DLL 未触及。验证：`WM_NCHITTEST` 返回码实测正确（右缘 HTRIGHT、左缘 HTLEFT、底缘 HTBOTTOM）；手动发 `WM_NCLBUTTONDOWN HTRIGHT` 窗口尺寸变化，证明 GLFW 转发了非客户区消息给 `DefWindowProcW`；用户实测确认主窗口与设置窗口边缘缩放均正常可用。
- **低置信块 AI 复核：onnx 识别后仍低的块交 AI 视觉模型重读**（`config/app_config.{hpp,cpp}`、`engines/ai/ai_engine.{hpp,cpp}`、`app/ui/ui_flow_work.cpp`、`app/ui/ui_state.{hpp,cpp}`、`app/ui/ui_settings_page.cpp`、`app/ui/ui_recognize_page.cpp`、`core/types.hpp`、`config.example.ini`）：
  - **动机**：onnx tiny 的弱项（手写体 40.1%、裁剪鲁棒性 44.8%、复杂版面）恰是 VLM 强项；`rec.refine` 已救过一轮，但「放大重识别后仍然低」的硬块仍需要更强的模型。定位是**低置信块的 AI 复核**，不是整体准确率提升（那要靠模型档位与评测集）。
  - **触发条件**：`ai.refine_enabled=1`（**默认关**——网络往返秒级且可能被幻觉改错）+ `ai.api_url` 已配置 + 当前是 onnx 引擎 + 存在置信度低于 `ai.refine_threshold`（默认 0.9，刻意高于 refine 的 0.75——实测 onnx 对糊图「自信地错」，字符级错误的块置信度仍 >0.88，0.5 阈值零触发）的块。
  - **流程**：筛块（超过 `ai.refine_max_blocks`，默认 5，时按置信度升序取最低的 N 块）→ `cv::imdecode` 原图 + 按块外接矩形裁小图（外扩 4px 边距防 det 框贴边切字）→ `AIEngine::recognizeRegions` **一次请求**携带全部图片（OpenAI 兼容多模态数组，图片按「图 1/图 2...」编号）→ 模型按「编号. 文本」逐行输出 → 解析按行首编号匹配，缺行视为空串。
  - **替换策略（关键决策）**：AI vision 接口 `confidence` 恒 0，现有 refine 的「更可信才替换」规则对 AI 结果**永远换不进去**——故改为**无条件替换**，但块标记 `reviewedByAI` + `confidence` 置 0（无置信度语义），状态栏追加「AI 复核 N 块」，结果卡额外渲染蓝色横幅「✦ 已用 AI 复核 N 个低置信块并替换结果，AI 可能出错，建议人工核对」（蓝色系与黄色警示区分：复核是「已处理、请核对」，警示是「结果可疑」）。幻觉风险下用户必须能看出哪些块是 AI 改的——这是无条件替换的安全网。
  - **失败不阻断**：AI 复核失败（网络/超时/无 content）保留 onnx 结果，状态栏提示「AI 复核失败: <原因>」，主流程继续。
  - **设置页**：「AI 识别」卡新增「低置信块 AI 复核」复选框 + 触发阈值（0.1~0.99，默认 0.9）+ 块数上限（1~20，默认 5）两个输入框（`addClampedInput`，钳制复用 `clampRefineThreshold` / 新增 `clampAiRefineMaxBlocks`）。
  - **测试**：`validate_config_test` 新增 case23（22 断言：默认值 / 缺键保持默认 / 正常解析 / 阈值越界钳制 / 非法文本回落 / 块数钳制 / 纯函数直测 / 落盘与 round-trip / 开关关落盘）。累计 **203 断言**。
  - **影响面**：仅 GUI 编排层；CLI/HTTP/DLL 通道不经过 `doWork`，不受影响（将来若普及需把逻辑下沉到引擎层）。`OcrBlock` 新增 `reviewedByAI` 字段默认 false，onnx/翻译/session 路径零感知。
- **AI 引擎无文字图处理：system prompt 加 `NULL` 哨兵指令 + 引擎侧精确判定**（`engines/ai/ai_engine.cpp`、`app/ui/ui_flow_work.cpp`）：
  - **问题**：reasoning 模型（实测本地部署的推理型视觉模型）在无文字图上**不会输出空串，而是描述图片**——旧 prompt 下 5/5 全部返回「There is no text to recognize in this image.」「（无文字）」「No text」这类元叙述，被引擎当 OCR 文本原样上屏；且 AI vision 接口 `confidence` 恒 0，低置信度警示也挡不住。
  - **方案演进（两条更"聪明"的路都不可靠，实测否决）**：① 只加「无文字则输出空字符串」→ 5 轮 5 种花样（`⚗` / `null` / ` ```{}``` ` / `Empty.` / `Empty string`），模型根本不守模糊指令；② 引擎侧做元叙述启发式过滤（正则 + 元词占比）→ 29 样本反复误判，`I need to buy milk`、`TEXT`、`No text on the label...` 全被误杀，纯启发式不可靠。
  - **落地方案**：system prompt 改为「输出图中识别文本，原样照抄；不解释、不描述图片；**若无可读文字，输出 exactly: `NULL`**」。给模型一个**精确可判定**的目标，比「留空」可靠得多。引擎侧对 `content` 做 trim + 大小写不敏感的**精确全等**判定（非 contains / 非正则），命中则返回 `ok=true` + 空 blocks——无文字不是错误，与 onnx 引擎检不出 block 的语义一致。实测 **8/8 全对**：泄漏图 5/5 输出 `NULL`，有字图 3/3 正确识别；纯白图边界同样正确。
  - **顺带修 `max_tokens` 截断的报错语义**：`content` 为空时区分两种成因——`finish_reason=length`（思维链耗尽预算，实测 `max_tokens=20` 时 content=0 / reasoning=101）报「AI 响应被截断（max_tokens 不足，思维链耗尽预算）」，其他情况仍报「AI 响应无 content」。引擎硬编码 2000 通常够用，但用户改小后会撞上前者。
  - **状态栏提示**：OCR 源（0=截图 / 1=剪贴板图）识别成功但文本为空时，状态追加「| 未识别到文字」——否则只显示「完成」，用户会以为识别出了空内容或程序出错。剪贴板文字源（2）不加此提示：空串是用户给的内容，不是识别结果。
  - **影响面**：仅 AI 引擎；onnx / translate / core 均未触及。下游对空 blocks 本就安全（`session.cpp` 的 `fillConfidence` 与 `ui_flow_work.cpp` 均有 `!blocks.empty()` 守卫）。

- **AI 设置卡精简：删除「服务商」5 段选择（`ai.provider` 废弃）+ 翻译 OnlineApi 后端模型名独立成键**（`config/app_config.{hpp,cpp}`、`app/ui/ui_settings_page.cpp`、`engines/translate/translators.cpp`、`config.example.ini`、`README.md`、`docs/USAGE_GUIDE.md`）：
  - **`ai.provider` 是死配置，已删除**：原分段选择 `OpenAI / Doubao / Kimi / Zhipu / Ollama`（键 `ai.provider`）给用户「要为不同厂商做适配」的心理暗示，但全项目**没有任何消费点**读 `cfg_.ai_provider`——`engines/ai/ai_engine.cpp` 构造的请求体就是标准 OpenAI chat completions 格式（`model` + `messages` + `image_url`），而这 5 家全部提供 OpenAI 兼容接口，选哪家运行时行为完全一致。厂商差异早已被 `ai.api_url` / `ai.api_key` / `ai.model` 三件套吸收。删除枚举 `AiProvider`、`strToAiProvider` / `aiProviderToStr`、设置页分段控件与落盘行；「AI 识别」卡从 4 个控件瘦到 3 个（URL / Key / 模型名）。
  - **兼容性**：旧 config.ini 残留的 `ai.provider=xxx` 行落到 `loadConfig` 的「无匹配键」路径（if-else 链尾无 else），**静默忽略、不报错**，与历史上废弃的 tiny/paddle 路径键行为一致；下次 `saveConfig` 整份重写时自然抹掉，无需迁移代码。**特意没有**为它单加空分支——那会传递「此键仍受支持」的错误信号；也没打 `diag::log`，因为 `config/` 是底层库（CLI/HTTP/DLL 都链接），`app/diag_log.hpp` 在 GUI 层，反向依赖破坏分层，且 diag 开关此时尚未由配置启用。
  - **修翻译 OnlineApi 借用 `ai.model` 的 bug**：`OnlineApiTranslator::translate` 此前传 `cfg_.ai_model` 当模型名，但翻译卡的 OnlineApi 分支**只暴露 URL 和 Key，没有模型名输入框**——用户在 AI 卡填的视觉模型名（如 `qwen2.5-vl`）会被悄悄拿去翻译文本，要么失败要么输出乱码，且用户无处可改。对比 LocalHttp（`local_http_model`）与 LlamaCpp（`llamacpp_model`）都有各自字段，只有 OnlineApi 是借的。现新增 `translate.online_api_model` 键 + 翻译卡「翻译模型名」输入框，与另两个后端对称；**为空时回落借 `ai.model`**（旧 config.ini 无此键 → 行为不变，升级不炸）。
  - **测试**：`validate_config_test` 新增 case22（13 断言：默认空值 / 废弃键不 fail loadConfig / 其余键仍解析 / 5 个历史值全部静默忽略 / `online_api_model` 解析含 trim / 缺键保持空 / 落盘含新键且**不再含** `ai.provider` / `ai.model` 未受牵连 / round-trip / 空串 round-trip）；新增 `readAll()` 辅助函数读回整个文件做「落盘文本含/不含某键」断言。累计 **181 断言**。
  - **文档**：`config.example.ini`（废弃说明 + 新键）、`README.md`（功能清单双引擎描述 + 配置键表）、`docs/USAGE_GUIDE.md`（§引擎表 + 设置页描述 + 配置表）同步。
- **默认设置调整：识别后自动复制开 / 翻译关 / 分块检测开 / 二次识别开 / 增强预处理开 / 扩展图优化开**（`config/app_config.hpp`、`config.example.ini`、`docs/USAGE_GUIDE.md`、`docs/ARCHITECTURE.md`）：
  - `ui.auto_copy` `0 → 1`：使用姿势是「截一块 → 拿去别处粘贴」，自动复制省掉手动点按钮；
  - `translate.enabled` `1 → 0`：翻译走 MyMemory 免费接口（每日配额 + 依赖外网），默认关闭避免被动吃网络往返；需要时在「设置 → 翻译参数」卡勾选；
  - `det.tile_size` `0 → 512`、`rec.refine` `false → true`、`rec.enhance` `false → true`、`rec.graph_opt` `0 → 1`：四项均为「准确率优先」路径——分块只在大图（宽/高 > 1200px）触发、二次识别与增强只作用于低置信块（高置信块直通零开销），速度代价可控。
  - **兼容性**：旧 config.ini 显式写旧值（如 `ui.auto_copy=0`）时**按文件值解析**，用户选择优先于新默认；键缺失时才落到新默认（`loadConfig` 逐键解析，无「整份覆盖」逻辑）。`config.example.ini` 同步全部新默认值与说明，`README.md` 功能清单与配置键表同步（含 `rec.graph_opt` 新默认下的实测待复测提示）。
  - **测试**：`validate_config_test` 新增 case21（17 断言：8 个新默认值 + 旧配置缺键保持新默认 + 显式旧值优先 + round-trip + `resolveIntraThreads` 6 断言）。
- **推理线程数「自动」模式归一到上限 8（方案 A）**（`config/app_config.{hpp,cpp}`、`engines/onnx/ort_lifecycle.cpp`、`docs/ARCHITECTURE.md` §6.4）：
  - **根因**：`rec.intra_threads=0`（自动）时 ORT 按**全部逻辑核数**建 intra-op 线程池，且该线程池随 `CreateSession` 创建后**进程生命周期常驻**——idle 也占满调度配额与内存带宽，核多的机器（如 32 核）上表现为「GUI 明显卡顿、其他程序抢不到核」。
  - **方案**：新增纯函数 `resolveIntraThreads(v)`——`v > 0` 原样返回（尊重用户显式配置，不被上限覆盖）；`v == 0` 归一到 `min(逻辑核数, kAutoIntraThreadsCap=8)`。onnx 引擎 `start()` 用它替换原来的 `cfg.rec_intra_threads` 直接赋值，故传给 ORT 的 `SetIntraOpNumThreads` 恒 > 0。逻辑核数取 `std::thread::hardware_concurrency()`（与 ORT 默认口径一致），取不到时回落 cap。
  - **取值依据**：4~8 是 ORT 在「小模型 + 中等 batch」OCR 上的甜点区（实测 32 核机器 4 线程比默认 32 线程快约 8 倍）；上限 8 → 高核机器不再无谓铺线程，≤8 核机器行为完全不变。
  - **语义不变**：`cfg.rec_intra_threads` 与 GUI 输入框仍显示用户原值（0=自动），归一只影响「实际传给 ORT 的值」；`clampIntraThreads`（0=自动，1~256）不变。
- **设置页「应用」卡新增「退出」按钮 + 托盘「退出」改走应用层收尾通道**（`app/ui/ui_settings_page.cpp`、`app/ui/ui_flow.{hpp,cpp}`、`app/tray.cpp`、`app/main.cpp`、`app/ui/ui_clipboard.cpp`、`docs/ARCHITECTURE.md`、`docs/USAGE_GUIDE.md`）：
  - **「退出」按钮**（`btn_exit`，图标 `0xF2F5` power-off）：位于「重启」按钮正下方，语义为「保存配置 → 关闭常驻引擎 → 释放单实例互斥体 → `ExitProcess(0)`」，**不启动新进程**（与「重启」的唯一区别）。忙碌保护与 `restartApp` 同款（`g_busy` 为 true 时拒绝并提示「识别进行中，请等待完成后再退出」），保存走 `flushConfigSave` + `saveConfig` 双保险。新增 `exitApp(AppState&)`（`app/ui/ui_flow.cpp`）承载该流程，`restartApp` 保持不变。
  - **托盘「退出」改走自定义通道**：此前托盘菜单「退出」置位 `g_tray.exitRequested`，由 SDK 主循环消费后走 `glfwSetWindowShouldClose` 的**正常关窗路径**——该路径不会执行「保存配置 + 关引擎 + 释放互斥体」三步收尾，且托盘隐藏态下主循环在 `glfwWaitEventsTimeout` 空转、关窗时机不可控。现新增 `g_exitRequested` atomic 标志与 `eui_tray_consume_exit_requested()` / `eui_tray_peek_exit_requested()` 桥接（shadow 掉 SDK 同名符号）：托盘窗口过程置位 → 刷新线程 peek 驱动 `requestUpdate` → `compose`（UI 线程）consume 并调 `exitApp()`。`g_tray.exitRequested` 字段保留但不再被置位。
  - **文档**：`docs/ARCHITECTURE.md`（文件职责表 + §3.3 补「应用退出」）、`docs/USAGE_GUIDE.md`（设置页描述 + 交互流程第 10 条改为「应用重启 / 退出」）同步。
- **HTTP 服务「跟随 UI 同开同关」开关 + 控制台窗口默认隐藏**（`config/app_config.*`、`app/main.cpp`、`app/ui/ui_external_page.cpp/.hpp`、`config.example.ini`、`docs/USAGE_GUIDE.md`）：
  - **`external.http.follow_ui`**（bool，默认 `0`=不跟随，保持现状）：开启后 HTTP 服务随 GUI 启动而自动启动、随 GUI 关闭而停止。挂点在 `dslAppConfig()` 的 `onStart`（主窗口初始化后、首次 compose 前）与 `onShutdown`（UI 线程退出）两个 SDK 钩子上。由于 `onStart` 早于 compose 里的 `loadConfig`（state 尚未建立），两个钩子都**直接从 config.ini 读键**（新增 `readIniBoolEarlyDefault` / `readIniStringEarly`），不依赖 AppState，保持对称且无生命周期耦合。自动启动走与 GUI「启动服务」按钮相同的三道防线：端口预检（`isPortAvailable`）、`processRunning` 去重（已在运行则跳过）、`startHttpService` 失败静默（`diag::log`，不打扰用户）。受 `external.http.enabled` 授权开关约束——授权关闭时不自动起服务。GUI 关闭时仅停止跟随模式起的服务（手动启动的非跟随服务不停）。
  - **`external.http.no_window` 默认值 `0` → `1`**（2026-12-10 起默认隐藏控制台窗口）：服务后台运行无需看窗口；旧配置显式写 `0` 时仍显示窗口（尊重用户选择）。GUI 复选框语义相应反转为「**显示** HTTP 服务控制台窗口」（默认不勾选=隐藏，勾选=显示），更符合直觉。
  - **UI**：「外部入口」页 HTTP 卡片新增「服务跟随 UI 同开同关」复选框（`addCheckboxWithTip`，onChange 写 `live.cfg` + `saveConfig`）；「隐藏窗口」复选框改名为「显示窗口」并反转语义。
  - **配置层新增两个早期读取函数**：`readIniBoolEarlyDefault(path, key, defaultVal)`（键缺失返回调用方默认值，区别于 `readIniBoolEarly` 的「缺失→true」——用于默认关闭的开关，避免旧配置被误判）与 `readIniStringEarly(path, key, fallback)`（读字符串值，供端口预检）。
  - **测试**：`validate_config_test` 新增 case19（follow_ui 6 断言）与 case20（早期读取函数 6 断言），case18 更新为 no_window 默认 true；累计 146 断言。验证：全量构建零 error / 零 `/W4` 警告，validate_config_test 0 failure，ctest 全过。
  - **文档**：`config.example.ini` 与 `docs/USAGE_GUIDE.md`（外部入口页描述 + 配置键列表 + 配置表 + HTTP 章节说明）同步新键与 no_window 默认值变化。
- **`det.tile_size` 默认值 `512 → 384`：大图瞬时峰值 -38%、耗时 -20%**（`config/app_config.hpp`、`config.example.ini`、`app/ui/ui_settings_page.cpp`、`README.md`、`docs/USAGE_GUIDE.md`、`docs/ARCHITECTURE.md`、`engines/onnx/README.md`）：
  - **动机**：承接 arena 修复后的瞬时峰值分析——方案 A（关 MemPattern）已把峰值从 4.5GB 压到 1.5GB，剩余峰值主体是 det 单块 512×512 的 FPN+DB 中间张量链；块越小该链越短。
  - **bench 实测**（2559x1425 大图，`ocr_qf_bench --mem --keepalive`）：512 → 1.51GB / 1.74s；**384 → 928MB（-38%）/ 1.40s（反而快 20%）**；256 → 884MB（仅再 -4.7%，收益递减且耗时回升）。384 快于 512 的原因：单块推理耗时降幅超过块数增幅。
  - **代价**：检出块 116 → 109（-6%，分块边界去重差异），是否影响准确率需评测集确认（项目暂无评测集，为已知待办）。
  - **连带修改**：设置页「大图分块检测」勾选逻辑恢复值 `512 → 384`、块大小输入框占位与提示文案同步；`validate_config_test` case21 的 3 处默认值断言 `512 → 384`。
  - **兼容性**：旧 config.ini 显式写 `det.tile_size=512` 的用户不受影响（按文件值解析）；键缺失时落到新默认 384。

### 修复

- **POST_BUILD 补拷默认 ONNX 模型到 `build/assets/`（clean 构建后设置页报「模型目录缺失」）**（`CMakeLists.txt`、`PACKAGING.md`）：OCR_qf 的 POST_BUILD 此前只拷字体与图标，漏掉 `assets/models/`（PP-OCRv6_tiny 的 det.onnx / rec.onnx）——GUI 按 exe 目录相对解析 `onnx_model_dir`（`app/ui/ui_state.cpp` 的 resolvePath / engineAvailable），旧 build/ 里是早前手工拷贝的模型掩盖了缺口，clean 重建后设置页显示「未检测到可用的 onnx 引擎（模型目录缺失）」。POST_BUILD 增加 `copy_directory` 一步整目录拷 `assets/models/`（递归、新模型文件自动跟进）到产物目录 `assets/models/`；在 build/ 下运行的 CLI/HTTP/DLL 同样受益。
- **第二次截图预览停留第一张（连续识别不刷新原图预览）**（`app/ui/ui_flow_work.cpp`）：结果卡原图预览经 `ui.image` 文件源加载，EUI-NEO 按 source 路径变化重载图片——原图此前以固定名 `ocr_qf_last_shot.png` 保存、每次覆盖，source 串不变致第二次截图的预览仍停第一张；清除记录后正常是因清除销毁预览元素、下次捕获重建才加载新文件。改序号文件名 `ocr_qf_last_shot_<GetTickCount64>.png`，写前以 FindFirstFileA/DeleteFileA 清掉旧 `ocr_qf_last_shot*.png`（临时目录恒留一张、不累积）。用户真机复测确认：连续截图各自显示最新一张。
- **ORT arena 内存上界：大区域识别不再把私有字节撑到数 GB**（`config/app_config.{hpp,cpp}`、`engines/onnx/ort_lifecycle.cpp`、`engines/onnx/ort_engine.hpp`）：承接上一条「内存增长排查」——排查确认应用无泄漏，但 ORT `EnableMemPattern` 的默认 arena 按「历史最大输入形状」扩容并驻留，单次大区域截图可把私有字节一次性撑到 6~15GB 且**不回落**（重启才清）。新增配置键 `rec.arena_limit_mb`（0=关闭上界，默认；>0=arena 上限 MB，钳 256~16384）：开启时引擎在 `CreateEnv` 后经 `CreateArenaCfg`（**kSameAsRequested 精确扩容**，避免 kNextPowerOfTwo 的 2 倍预留提前吃掉上限内空间）+ `CreateAndRegisterAllocator` 注册 det/rec 共用的带上限 arena。
  - **关键教训（A/B 实测定理）**：仅注册 env 级 allocator **拦不住**暴涨——mem_pattern 的分配规划走 **session 默认 arena**，env 注册的 allocator 并不接管它（实测 limit=2048 下大区域识别仍冲 5.5GB，与 limit=0 无差别）。必须同时 `DisableCpuMemArena(options)` 关掉 session 默认 arena，分配才落到带上限 allocator，上限才真正生效。第一版只注册不关 arena，用户实测「结果没变化」即此因。
  - **可观测性**：注册/关闭失败不再静默（上一版静默失败导致排查绕弯），经 `diag::logFormat` 写诊断日志（受 `diag.enabled` 控制）。
  - **验证**：`bench --mem --keepalive` 对 2559x1425 大图（`tools/make_big_test.cpp` 生成）A/B 实测——对照（limit=0）第 2 轮私有字节 5.5GB；修复后（limit=2048）4 轮稳定 36~40MB；diag 日志确认 `ORT arena limit registered: 2048 MB`。ctest 19/19。
- **GUI 长时间运行内存持续增长**（`app/ui/ui_clipboard.cpp`、`app/ui/ui_external_page.cpp`、`bench/bench_main.cpp`、`CMakeLists.txt`）：用户反馈应用使用越久内存占用越高。逐条排查（EUI-NEO 元素累积 / 回调闭包 / ORT、WinHTTP、GDI、llama.cpp 句柄 / toast / 诊断日志 / 配置防抖）后锁定两处 GUI 进程内的真问题：
  - **增长主因——busy 期间高频重建元素树**：`ui_clipboard.cpp` 的刷新线程在 `g_busy` 期间以 **100ms（10Hz）** 节奏驱动 `requestUpdate()`，每次触发完整 compose 重建整棵元素树（设置页约 50 个控件），OCR 一跑数百毫秒到数秒，期间产生大量元素 / 回调 / 字形缓存的创建销毁 churn。现降频至 **500ms**：spinner 与「处理中...」状态行观感无影响，`doWork` 结束时 `finish()` 仍会 `requestUpdate`，结果上屏不受影响；托盘轮询同节奏，点击后最迟 500ms 被消费。
  - **常驻增长——每帧全系统进程枚举 + Winsock 引用计数泄漏**：`ui_external_page.cpp` 的 `renderExternalPage` 每次 compose 都调 `detectExternal()` → `processRunning()` 做全系统进程枚举（`CreateToolhelp32Snapshot` 快照可达数百 KB）；`isPortAvailable` 每次调用都 `WSAStartup` 却从不 `WSACleanup`（可重入引用计数只增不减）。现新增**进程快照节流缓存**（TTL 1s，TTL 内复用上次结果，`findProcessIdByName` 因需真实 PID 仍直接枚举）+ Winsock 改为**进程级一次初始化 + static `WinsockCleanupGuard` 配对 `WSACleanup`**。
  - **验证工具**：`bench` 新增 `--mem` 内存回落验证模式（`GetProcessMemoryInfo` 采样私有字节 / 工作集），`--mem --keepalive` 复刻 GUI 引擎常驻复用路径；判据用「末 3 轮均值 − 第 2 轮值」跳过 ORT arena 首轮冷启动高水位，避免假阳性（阈值 4MB）。CMake 给 bench 目标补 `psapi` 链接。
  - **实测**：keepalive 15 轮私有字节第 2→15 轮仅涨 **36KB**（平台期，引擎层无泄漏）；stop/start 12 轮 stop 后回落正常。相对基线 ~131MB 增量但不再增长，属 ORT `EnableMemPattern` arena 按历史最大输入形状预留的**环境性高水位，非泄漏**。验证：GUI 全量构建零 error / 零 `/W4` 警告，ctest 19/19。
- **全项目回调悬垂引用排查 + 清理一处隐患捕获**（`app/ui/ui_external_page.cpp`）：承接上一条 `addInput` 闪退修复，对全部跨帧事件回调（`onClick`/`onChange` 等 27 处）与 `std::thread` 捕获（6 处）逐一核实捕获列表的 `&` 前缀与被捕获对象来源。结论：`&live`/`&st`/`&field` 均为 `ui.state<AppState>` 引用或 `AppState` 成员（跨帧稳定，安全）；`clampFn`/`onToggle`/`avail`/`stPtr`/`doRefresh` 均为**值捕获**（安全）。唯一问题：`ui_external_page.cpp` 的 `btnStart.onClick` 捕获了 `&ext`，而 `ext` 是本页 `detectExternal()` 返回的**栈上局部值**——回调体当前未使用 `ext`（不崩），但捕获栈对象引用属隐患（将来若有人往回调里加 `ext.xxx` 即悬垂，编译器不提醒）。已移除该无用捕获并加注释说明。验证：GUI 全量构建零 error / 零 `/W4` 警告，ctest 19/19，`OCRQF_SELFTEST=1` 自检退出码 0。
- **设置页所有文本输入框「输入即闪退」**（`app/ui/ui_widgets.cpp` `addInput`）：用户在 AI 识别卡片（或 onnx 模型目录、MyMemory 邮箱等任一文本框）里输入内容立刻闪退，弹出 Windows 错误对话框。根因是 **`ctx` 悬垂引用**——`addInput` 的 `onChange` lambda 按引用捕获了 `const SetCtx& ctx`，而 `ctx` 是 `renderSettingsPage` 栈上的局部对象；EUI-NEO 是 retained-mode，`onChange` 存进 Element 后跨帧存活，用户真正敲键盘时 `ctx` 早已析构，回调读写释放的栈内存（`ctx.refresh` / `ctx.st`）→ 闪退。这与 2026-12-08 修复的数值框闪退（`settings_input.hpp` 记录的悬垂引用）是**同一类根因**，但当时只修了 `addClampedInput`（改用 `ctx.st` 指针），漏掉了 `addInput`。修复：compose 期把回调真正用到的两个值取出按值捕获——`AppState* stPtr = ctx.st`（活在 `Ui::StateStore`，跨帧稳定）与 `bool doRefresh = ctx.refresh`；`field` 本身是 `AppState` 成员（`std::string&`），引用跨帧有效，维持引用捕获。**影响范围**：设置页/识别页共 14 个 `addInput` 输入框全部存在此缺陷（AI URL/Key/模型名、onnx 模型目录/runtime、MyMemory 邮箱、在线/本地 API、llama.cpp 等），一次修复全部治好。验证：GUI 全量构建零 error / 零 `/W4` 警告，ctest 19/19，`OCRQF_SELFTEST=1` 启动自检退出码 0 无崩溃。
- **截图识别闪退：GetDIBits 24bit 每行 4 字节对齐溢出**（`core/screen_grab/screen_grab.{hpp,cpp}`、`app/screen_capture.cpp`）：`grabRegionToBmp` 按 `rw*rh*3` 分配 DIB，但 `GetDIBits` 24bit 的每行按 4 字节对齐（`paddedRow=(rw*3+3)&~3`），`rw*3` 非 4 倍数时实写 `rh*paddedRow` 字节溢出缓冲区 → 选区宽度非 4 整除倍数时闪退。修法：① DIB 改按 `rh*paddedRow` 分配；② `grab::regionToBmp` 增第 7 参 `int dibStride = 0`（源 DIB 行跨度，0=默认 `dibW*3`，向后兼容），`grabRegionToBmp` 显式传 `paddedRow`。
- **3 个截图交互测试 LNK2019（全量构建链接失败）**（`CMakeLists.txt`）：`ocr_qf_add_interactive_test` 助手把 `app/screen_capture.cpp` 编进交互测试，而它调用 `grab::regionToBmp` / `grab::grabFullScreen`（`core/screen_grab`）——助手只链 `ocr_qf_common user32 gdi32`，缺 `ocr_qf_screen_grab`。补链后 capture / capture_cancel / capture_phys 三个交互测试恢复链接。

### 变更

- **侧栏图标钮圆角改方弧（用户反馈「太圆」）**（`app/main.cpp`）：新增 `kNavRadius = 6.0f`，三个导航钮（识别/设置/外部入口）以 `.radius()` 覆盖按钮默认 overlay 圆角（32px 宽钮上近胶囊），选中态绿底改为方弧；构建零新增警告。
- **识别页顶部操作条与设置折叠解耦（mockup A · commit D：操作按钮常显）**（`app/ui/ui_recognize_page.cpp`）：
  - **操作条提升**：三个输入源（截图/粘贴图片/粘贴文本）自设置卡内「识别输入」分组提升为常显顶部操作条（带图标 160×36；`inW < 480` 退化为 36px 纯图标钮保可点）；右缘「识别设置 ▾ / 收起设置 ▴」开关独立控制设置卡折叠——解掉 commit C 折叠卡连带收起操作按钮的副作用。
  - **设置卡瘦身**：仅展开态渲染（`if (!rs.collapseConfigCard)`）；卡头只留 chips 状态条（当前引擎/翻译/AI 复核），折叠按钮迁至操作条；「识别输入」分组（三按钮 + 提示文案）整块删除；引擎与翻译、AI 快捷配置两组不变；卡体提为 `cfgBody` lambda，卡片改 `components::card` 手动编排。
  - **验证**：零新增警告；ctest 20/20；识别页折叠/展开双态实机截图——折叠态仅操作条 + 结果卡，展开态 chips 卡头 + 两分组完整。
- **识别页配置卡默认折叠（mockup P1 ③ · commit C：首屏留给结果卡）**（`app/ui/ui_state.{hpp,cpp}`、`app/ui/ui_recognize_page.cpp`、`CMakeLists.txt`、`tests/unit/ui_state_defaults_test.cpp`）：
  - **卡头状态条常显**：`collapseConfigCard`（默认 true，清空结果不重置，配置偏好）控制卡 1 折叠——折叠时卡头保留「当前引擎 / 翻译后端 / AI 复核」chips 一行 + 右缘「展开配置 ▾」按钮；展开后显示原三分组（引擎与翻译 / 识别输入 / AI 快捷配置）。
  - **守护测试**：`tests/unit/ui_state_defaults_test.cpp` 8 断言（AppState/RenderState 折叠默认值），`ocr_qf_add_test` 自动注册（ctest 19→20）。
  - **验证**：零新增警告；ctest 20/20；识别页首屏（折叠）与展开态实机截图双态确认。
- **设置标签带三档（settings2 · commit B：settingsNavTier 纯函数 + 窗内设置页档位驱动）**（`app/ui/settings_nav_tier.hpp`、`app/ui/ui_settings_page.cpp`、`app/ui/ui_widgets.cpp`、`CMakeLists.txt`、`tests/unit/settings_nav_tier_test.cpp`）：
  - **档位纯函数**：`settingsNavTier(contentW)`——Wide ≥1000 / Medium ≥760 / Narrow <760；图标开关（Wide 带图标、中/窄仅文字）、标签宽钳制（Wide [96,192]、中/窄 [84,112]，字号 24px 下图标+5 字需 ≥192 才不截断）、内容内边距（22/14/10）、标签行数（≥460 一行、否则两行 3+2）、脚注位置（Narrow 退内容下）——全部单一来源纯函数；主入口几何（tabW/tabRows/tabStripH/scrollH/contentPad）改由档位派生，替换 commit A 的定值。
  - **navItem 图标可选**：`iconCode==0` 跳过 `btn.icon`（中/窄档仅文字）；标签循环改 `tabLoop` lambda，rows==2 时追加第二行 `settings.tabs2`（EUI row 无 wrap API，换行以两行实现）。
  - **守护测试**：`tests/unit/settings_nav_tier_test.cpp` 21 断言（档位边界 1000/999/760/759/0、图标开关、宽钳制含 @800 落区间与 @2000 上限、内边距、行数 460/459、脚注位置），`ocr_qf_add_test` 自动注册 ctest（18→19）。
  - **验证**：`ninja OCR_qf tests` 零新增警告；`ctest` 19/19；1200/900/520 三档实机截图——宽档图标+全标签不截断、中档仅文字+脚注在头行右、窄档两行标签+脚注退内容下。
- **设置页窗内化（settings2 · commit A：图标栏侧栏 + 窗内切页 + 横排标签带）**（`app/main.cpp`、`app/ui/ui_settings_page.{hpp,cpp}`）：
  - **侧栏升格**：窄屏变体（48px 图标栏）升为唯一形态——识别/设置/外部入口三个纯图标按钮，选中态 = `currentTab` 高亮；宽屏不再显示文字侧栏。
  - **窗内切页**：`rs.currentTab==1` 把设置页挂进主内容区（设置页自绘头行 + 标签带 + 滚动区）；设置子窗口机器整组删除（settingsWindowCompose / openSettingsWindow / settingsWindowAlive / g_settingsCloseRequested / 僵死壳判定 / 子窗口定位与剥样式）——窗内页没有窗口生命周期，「关窗→重开」竞态整类消失。
  - **设置页本体**：头行（品牌 + 搜索框 + 自动保存脚注）+ 5 分区横排标签带（`widgets::navItem`，宽夹 [96,132]）+ 内容滚动区；5 分类分组、行式列表与搜索语义不变。
  - **验证**：`ninja OCR_qf` 零新增警告；`ctest` 18/18；实机截图识别/设置/外部入口三标签切换正确、设置页头行 + 标签带 + 内容渲染正常。
- **P0 结构重构：CMake 样板收敛 + 测试迁 `tests/` + 新增 `docs/DEVELOPMENT.md`**（`CMakeLists.txt`、`tests/`、`docs/DEVELOPMENT.md`、`README.md`、`docs/TESTING.md`、`docs/USAGE_GUIDE.md`、`docs/API_REFERENCE.md`、`.github/workflows/ci.yml`、`tools/make_repeat_test_img.cpp`）：结构评审后的 P0 三条，行为口径不变、纯结构收敛。
  - **CMakeLists 收敛（649 → 514 行）**：新增 `ocr_qf_common` INTERFACE 库——include root + deps/include、`/utf-8`、`NOMINMAX` 只写一次，所有非 GUI 目标链接（GUI 目标不链接、保持显式标志，避免重编 GUI）；抽出 `OCRQF_CORE_SOURCES` / `OCRQF_SHELL_SOURCES` 共用源集合（GUI 与四外壳 / session_json_test 不再分别罗列同一组源）；新增 `ocr_qf_add_test()` / `ocr_qf_add_interactive_test()` 助手——测试源缺省 `tests/unit/<name>_test.cpp`、ctest 名自动去 `_test` 后缀、`RUNTIME_DLL` 选项保留条件注册。
  - **ctest 去重与命名统一**：`instance_control` 不再双重注册（旧版 CTest 块与内联各注册一次，ctest 19 项）；`status_layout` 旧内联注册名带 `_test` 后缀、与块内命名不一致——现统一为去后缀命名。本地 ctest 18 项 / CI 16 项，与文档口径一致。
  - **tests/ 迁移（22 个文件）**：18 个单元测试入 `tests/unit/`（17 个自 `app/`、`screen_grab_test` 自 `core/screen_grab/`）；3 个截图交互测试（capture / capture_cancel / capture_phys）入 `tests/interactive/`；`make_repeat_test_img.cpp` 自 `app/` 迁 `tools/`（`app/` 只保留 GUI 源）。include 全为根相对路径，除 3 个 capture 测试的 screen_capture.hpp include 加 app/ 前缀外零改动；14 个文件头注释路径同步。
  - **新增 `docs/DEVELOPMENT.md`**：仓库布局与新文件落位约定、构建目标与 rc.exe 坑、测试速览、提交约定、已知坑；`CMakeLists.txt` 中原悬空引用（指向当时不存在的本文件）变为可达。ADR 中旧测试路径按历史记录保留不回改。
  - **文档口径统一（13/17/18/19 漂移）**：README / TESTING / USAGE_GUIDE / ci.yml 统一为「tests 聚合 18 个测试可执行文件；ctest 本地 18、CI 16」；TESTING 表补 `compat_layer_test` 行（74 断言）与 §2.3g 小节、§3.2 清单补 4 个 exe；`docs/API_REFERENCE.md` 的 session_json_test 路径更新。
  - **验证**：本机重 configure + 构建零 error、自有代码零 `/W4` 警告（存量 D9007/D9025 命令行提示不计）；`ctest` 18/18 通过（28.76s）；compat_layer_test 直跑 74/74。
- **perf(capture)：选区直抓替代整屏快照，预览位图用后即释**（`app/screen_capture.cpp`）：选区抓屏改 `grabRegionToBmp` 直抓——覆盖窗销毁后屏幕 DC 即桌面，对选区直接 `BitBlt`（源矩形=选区）再经 `grab::regionToBmp` 恒等裁切编码，不再「整屏快照 + 裁切」，省掉一次全屏拷贝；全屏抓走 `grab::grabFullScreen`（core/screen_grab，无全局状态）。新增 `PreviewBmpGuard`（析构清 `g_screenBmp`）——预览缓冲会话结束即释放、不跨流常驻（idle 基线 −11MB）；删旧 `grabScreen` / 本地 `regionToBmp` / `g_screenW` / `g_screenH`。
- **refactor(log)：诊断日志归一——`refineDiagLog` 转发 `diag::dlog` 单一入口**（`app/diag_log.hpp`、`core/diag_switch.hpp`、`engines/onnx/ort_refine.cpp`）：`app/diag_log.hpp` 新增 `dlog()`（`log()` 别名）；`core/diag_switch.hpp` 只留开关 + 轮转常量（Win32 细节归 `app/diag_log.hpp`）；`ort_refine.cpp` 删自带 `refineDiagLog` writer（fopen_s/轮转/时间戳），改转发 `diag::dlog`——诊断日志写入路径收敛为单一入口。
- **build(cmake)：`install()` 一键打包规则**（`CMakeLists.txt`、`PACKAGING.md` §4.1）：`cmake --install build --prefix <dir>` 直接产出 PACKAGING §1 的包布局——四产物（GUI/CLI/HTTP/DLL+.lib）、运行时 dll（探测到才装）、assets（字体/图标/models）、docs/ 整目录与顶层文档；`ocr_qf_bench` 不进包。三处 install() 填不了的缺口仍需手动补（Font Awesome 字体、config.ini 生成、VC++ redist），见 PACKAGING.md §4.1。
- **docs：新增决策记录 `docs/decisions-memory-creep.md`**：GUI 逐流内存爬升定性为「碎片/arena 饱和型次线性增长」（50 流 soak 实测），暂不改码。

## [v1.0.5] - 2026-12-09

### 新增

- **HTTP 服务控制台窗口隐藏开关**（`config/app_config.*`、`app/ui/ui_external_page.cpp/.hpp`、`app/launcher.cpp`、`config.example.ini`）：此前 GUI「启动服务」按钮或统一入口 `OCR_qf.exe --http` 拉起的 `ocr_qf_http.exe` 是 console 子系统、必弹一个黑色控制台窗口，用户觉得碍事。现新增配置键 `external.http.no_window`（bool，默认 `0`=显示窗口，保持现状）：开启后 `CreateProcessW` 传 `CREATE_NO_WINDOW`，服务仍后台正常运行、只是无窗口可看。
  - **UI**：「外部入口」页 HTTP 卡片新增「隐藏 HTTP 服务控制台窗口」复选框（`addCheckboxWithTip`，onChange 写 `live.cfg` + `saveConfig` 立即落盘）。
  - **启动路径统一**：GUI「启动服务」按钮（`startHttpService` 加 `noWindow` 参数）与统一入口 `--http` 转发（`forwardTo` 加 `hideWindow` 参数 + `readIniBoolEarly` 读键）共用同一配置键，行为一致；仅影响下一次启动的进程，已运行的服务不受影响。
  - **测试**：`validate_config_test` 新增 case18（6 断言：默认值 / yes/1 解析 / 0 解析 / 旧配置缺键保持默认 / round-trip）。验证：全量构建零 error，ctest 19/19，validate_config_test 0 failure。
  - **文档**：`config.example.ini` 与 `docs/USAGE_GUIDE.md`（配置表 + HTTP 服务章节）同步新键说明。
- **HTTP 接口标准化：新增 Umi-OCR 与 OpenAI 两条兼容路由**（`http/compat_layer.hpp/.cpp`、`http/main.cpp`、`CMakeLists.txt`、`docs/API_REFERENCE.md`）：让 OCR_qf 的接口「说通用语」，第三方工具不改代码即可直连，不再为每个客户端做适配。背景：StarPie 等工具的 OCR 走两条互不相通的路——「自定义 HTTP」默认打 Umi-OCR 格式、「AI 视觉大模型」打 OpenAI 兼容端点；此前 OCR_qf 只有自有的 `/ocr`（字段 `image_base64`、响应 `ok`/`original_text`），两边都接不上。
  - **`POST /api/ocr`（Umi-OCR 兼容）**：请求字段 `base64`（Umi 官方契约，**不是** `base64_data`）+ 可选 `options.data.format`（`text` 默认 / `dict`）；响应为 Umi 契约 `{code, data, time, timestamp}`——`code` 100 成功 / 101 无文本 / 102 解码失败 / 103 引擎失败（102/103 为本项目扩展码），`time` 单位**秒**（内部毫秒已换算），`timestamp` 为 Unix 秒。StarPie「自定义 HTTP」填 `http://127.0.0.1:<port>/api/ocr` 即可直连。
  - **`POST /v1/chat/completions`（OpenAI 兼容）**：解析 `messages[].content[].image_url.url` 的 data URI（取最后一张图，兼容 `image_url` 为字符串、`content` 为字符串等简化形态），响应为 OpenAI `chat.completion` 形态（`id`/`object`/`created`/`model`/`choices`/`usage`）。**能力边界已在文档与 `--help` 中明示**：OCR_qf 是 OCR 引擎而非视觉大模型（无 VLM），只返回识别纯文本，客户端的 LaTeX/表格/互译等输出解析模式不受支持；响应附扩展字段 `ocr_engine:true` 供客户端识别。`usage` 为估算值（prompt 恒 85、completion 按字符折算），仅供展示不计费。
  - **实现要点**：兼容层是**纯函数**（`http/compat_layer.cpp`，不依赖 Winsock/引擎/OpenCV），识别逻辑仍走 `g_session.recognize` 同一条路径，避免两套识别实现行为分歧。OpenAI 请求体是深层嵌套 JSON，**超出 `core/json_parse` 扁平解析器的设计范围**（其数组 depth 计数对「数组套对象」结构会误报「尾部存在多余数据」），故 `extractOpenAiImageBase64` 改用纯字符串扫描定位 `image_url`，不依赖解析器嵌套能力。
  - **测试**：新增 `compat_layer_test`（74 断言：stripDataUriPrefix 7 / extractOpenAiImageBase64 12 / extractOpenAiModel 4 / toUmiJson 11 / sessionToUmiJson 9 / toOpenAiJson 19 / toOpenAiErrorJson 7 / makeChatCmplId 5），把对外契约（字段名、类型、状态码、ms→s 换算）钉死防回归。ctest 由 18 项增至 **19 项**（本地），CI 由 16 增至 **17 项**。验证：全量构建零 error / 零 warning（`/W4`），本地 ctest 19/19，真实截图端到端实测 `/api/ocr`（text + dict 两格式）与 `/v1/chat/completions` 均正确识别透传中文菜单文字，缺字段 / 无图错误路径返回预期错误体。
  - **文档**：`docs/API_REFERENCE.md` 路由表加入两条兼容路由，新增 §1.12（Umi 契约 + StarPie 接入配置）与 §1.13（OpenAI 契约 + 能力边界警示）；`http/main.cpp` 的 `--help` 同步列出两条路由与能力说明。
- **无头抓屏能力接入（第一步），非 GUI 形态获得截图识别能力**（`core/screen_grab/`、`cli/main.cpp`、`http/main.cpp`、`dll/ocr_qf_api.hpp`、`dll/ocr_qf_dll.cpp`、`config/app_config.*`、`CMakeLists.txt`）：GUI 版有「截图 → 识别」入口，但 CLI / HTTP / DLL 三个非 GUI 入口只能接收「已存在的图片」。根因不是能力缺失——`app/screen_capture.cpp` 零 EUI-NEO 依赖、输出 BMP 字节正好是 `core/session` 的入参格式——而是没人把它接进非 GUI 目标。本步从 `app/screen_capture.cpp` 提取 `grabScreen` / `regionToBmp` 为可独立单测的纯函数，新建 `core/screen_grab/` 模块（`grabScreenRegion` / `clampRect` / `regionToBmp` / `findWindowRect` / `grabFullScreen`），提供**无交互**抓屏（整屏 / 指定窗口 / 指定矩形），供三入口共用。决策与方案见 [`docs/decisions-capture-capability.md`](docs/decisions-capture-capability.md)（已评审通过）。
  - **CLI**：新增 `--capture-full` / `--capture-window <标题>` / `--capture-rect X,Y,W,H` 三个输入源（输入由四选一变为五选一）；`--capture-rect` 格式解析为严格模式（`12abc` 被拒绝，不走 `atoi` 静默截断）；抓屏失败退出码 **8**（新增，与 7 的区分：7 是「你给我的输入我读不到」，8 是「你要我现场抓，我抓不到」）。
  - **HTTP**：新增 `POST /capture`（只抓屏返回 base64 BMP + 尺寸）与 `POST /ocr_capture`（抓屏 + 识别一步到位）两条路由；`source` 字段取 `full` / `window` / `rect`，`rect` 用 `"x,y,w,h"` 字符串（与 CLI 参数格式一致，降低用户切换心智负担）；`monitor` 源在 HTTP 侧不注册（多显示器语义对远程调用方无意义），传入回 400；抓屏目标未找到 → 404，其余抓屏失败 → 500。
  - **DLL**：新增 `ocr_qf_capture`（只抓屏，**不需要 init**，BMP 字节写入缓冲区）与 `ocr_qf_capture_ocr`（抓屏 + 识别一步到位，**需先 init**，结果 JSON 的 `input` 字段标注 `capture:<source>`）两个导出；新增 `OqrCaptureRequest` C 结构体与 `OQR_CAPTURE_FULL/WINDOW/RECT/MONITOR` 四个源常量；新增错误码 `OQR_ERR_CAPTURE`(8)。
  - **配置**：新增 `external.http.interactive_capture`（bool，默认 `false`）与 `external.http.capture_timeout_sec`（int，默认 `60`，合法域 10~300，`clampCaptureTimeout` 钳制）两个键——这是**第二步覆盖层接入**的开关与超时，第一版无头抓屏不受此开关限制。
  - **GUI**：「外部入口」页 HTTP 服务卡片新增「允许 HTTP 交互式截图」复选框与「交互式截图超时（秒）」数值输入框（钳制 10~300，非法输入不改动字段，落盘走 `saveConfig` / `requestConfigSave` 防抖），对应上述两个配置键。
  - **构建**：新增 `ocr_qf_screen_grab` STATIC 库（链接 `user32` / `gdi32`）与 `screen_grab_test` 测试目标，四个外壳目标各加链接；`tests` 聚合目标纳入 `screen_grab_test`。
  - **测试**：新增 `screen_grab_test`（58 断言：clampRect 14 / regionToBmp 26 / findWindowRect 3 / grabFullScreen 3 / grabScreenRegion 12；实机用例只断言 ok+尺寸，不断言像素内容）；`validate_config_test` 新增抓屏超时钳制 17 例（116→134 断言）；`ocr_qf_dll_test` 新增抓屏导出 14 例（总用例 26→40）。ctest 由 17 项增至 **18 项**（本地 dll 齐全），CI（无 dll）由 15 增至 **16 项**。验证：全量构建零 error / 零 warning（`/W4` 门禁），本地 ctest 18/18，CLI / HTTP / DLL 三入口端到端实测抓屏识别成功。
- **GUI「外部入口」页新增 HTTP 服务「启动 / 停止」按钮**（`app/ui/ui_external_page.cpp/.hpp`、`app/ui/ui_state.hpp/.cpp`）：此前用户得起命令行敲 `ocr_qf_http.exe` 才能起服务，GUI 只能「看到」服务状态却不能一键启停。现 HTTP 卡片提供两个按钮直接拉起 / 关闭 `ocr_qf_http.exe` 进程。四个设计要点：① **端口预检**——启动前先 `bind` 探测目标端口（`isPortAvailable`），被占用直接状态行提示「端口 X 已被占用」，不盲启（避免服务起来即退）；② **异步复查**——`CreateProcessW` 后置 `httpSvcStarting` 标志禁用按钮防连点，1.5s 后线程复查 `processRunning` 再刷新，失败写状态行（警示色）而非弹 MessageBox（GUI 无控制台，弹框体验差）；③ **独立进程**——不传 `CREATE_NEW_PROCESS_GROUP`、不留进程句柄，GUI 退出后服务继续存活，需手动「停止服务」或任务管理器关闭；④ **文案消歧**——checkbox 文案从「已开启（点击关闭）」改为「已允许外部调用（点击撤销）」，明确它是「授权开关」（管 `OCR_qf.exe --http` 转发路径），与「启动服务」按钮（管实际进程）语义分离。`AppState` / `RenderState` 新增 `httpSvcStarting` / `httpSvcMsg` / `httpSvcMsgError` 三字段承载启停状态。验证：GUI 全量构建零 error / 零 warning（`/W4`），端口预检逻辑 8 例独立测试全过（含「8090 被占用 → 预检拦截」关键回归），启动 → 复查 → 服务响应 → 停止 → 端口释放全链路实测通过。

### 修复

- **HTTP 启动失败提示的中文乱码（发布前自查发现）**（`app/ui/ui_external_page.cpp`）：「启动服务」按钮的异步复查回调里，把 `startHttpService` 通过 `std::wstring& outErr` 回传的中文错误信息（如「未找到 ocr_qf_http.exe，请先编译 HTTP 目标」）拼进状态行时写成了 `std::string(startErr.begin(), startErr.end())`——`std::string` 的区间构造对 `wchar_t` 迭代器是**逐元素截断成 char**，中文经 UTF-16 编码每字占 2~3 字节，逐 wchar_t 只取低字节直接产出乱码，用户看到的是一串不可读字符而非真实原因。修复：新增文件内静态函数 `wideToUtf8()`，用 `WideCharToMultiByte(CP_UTF8, ...)` 做正确的 UTF-16 → UTF-8 转换（与 `ui_clipboard.cpp:71` 同一套做法；本文件 `:121` 的反向转换早已用它）。该缺陷由 `/W4` 的 **C4244**（`wchar_t` → `char` 可能丢失数据）暴露——此前 GUI 目标未单独重编，警告被增量构建掩盖。修复后 GUI 目标零 `/W4` 警告。
- **CI 红叉：`enhance_crop` / `session_json` 测试 0xc0000135（DLL 缺失）**（`CMakeLists.txt`）：这两个测试静态链接 `opencv_world455.lib`，进程启动即需 `opencv_world455.dll`；但该 dll 被 `.gitignore` 忽略不入库，GitHub runner 上 ctest 直接「找不到 opencv_world455.dll」弹窗退出（本地因 build/ 目录里有手动拷入的 dll 而一直通过，掩盖了问题）。修复分两层：① configure 阶段探测 `engines/onnx/runtime/` 下的运行时 dll（opencv_world455 / onnxruntime / providers_shared），存在则注册各目标（GUI/CLI/HTTP/DLL/bench/dll_test/两个 OpenCV 测试/两个造图工具）POST_BUILD `copy_if_different` 自动部署到产物目录，本地不再需要手动拷 dll；② dll 不存在的环境（CI）下，`session_json` / `enhance_crop` 两个测试不再注册进 ctest（其余 15 个纯逻辑测试照常跑），避免无条件注册导致的必然失败。验证：带 dll 环境 configure → POST_BUILD 自动部署 3 个 dll → ctest 17/17；模拟 CI（dll 缺失）→ 部署跳过、15 测试注册、ctest 全过。

### 清理（2026-12-09 仓库瘦身，累计约 1.3GB）

- **删除已下线路线的物理残留**：`engines/paddle/`（304MB，Paddle 推理运行时 + 多语言模型权重）、`runtime/`（773MB，tiny 路线的内置 Python 运行时，2026-12-09 起不再被任何代码引用）、`engines/onnx/runtime/opencv_world4100.dll`（62MB，paddle 路线旧版 OpenCV；onnx 引擎实际链接的是 455）。
- **删除模型目录中的 Paddle 死重量**：`assets/models/PP-OCRv6_tiny/{det,rec}/inference.{json,pdiparams,yml}` 共 6 个文件（约 6.4MB）。onnx 引擎只读 `det.onnx` / `rec.onnx`，这些 PaddlePaddle 框架专属文件自始就是死重量（见 `PACKAGING.md` §3）。
- **删除空的 `assets/icons_tmp/`** 临时目录（无任何引用）。
- **删除 `build/` 目录**（200MB）：内含约 20 个调试期遗留的 `.bat` 脚本（`run_tiny_*.bat` 等）与约 80 个调试输出/日志（`dbg_*.log`、`ti*.txt` 等），随目录一并清理；下次构建重新 configure 即可。
- 以上被删项均已移入 `.recycle_bin/`（gitignore，不入库），确认无误后可整体清空；`release/`、`.vs/`、`docs/`、`config.ini`、`.workbuddy/` 保留。
- 文档同步：`.gitignore` 删除 `/runtime/` 与 `engines/paddle/*` 忽略段、新增 `.recycle_bin/`；`docs/USAGE_GUIDE.md` 目录树去掉 `runtime/` 与 `build_runtime.py`；`dll/ocr_qf_dll.cpp` 路径约定注释去掉 `runtime/python`；`PACKAGING.md` §3 的 `inference.*` 条目改为「已删除」表述。

### 移除

- **tiny / paddle 两条 OCR 引擎路线整体移除，引擎架构改为注册表模式**：
  - **删除**：`engines/tiny/`（C++ 子进程引擎）、`engines/tiny_worker/`（Python worker）、`engines/paddle/`（外部 exe 引擎 + 308MB 运行时资产）、`core/pipe_reader.{hpp,cpp}`（子进程管道读取，仅这两条路线使用）、`tools/build_runtime.py`（内置 Python 运行时构建脚本）。`runtime/python/`（773MB，gitignore 不入库）不再被任何代码引用，可手动删除。
  - **配置字段下线**：`AppConfig` 的 `venv_python` / `tiny_worker` / `tiny_model_dir` / `paddle_exe` / `paddle_model_dir` 五个字段与 `cli::resolveVenvPython()` 移除；`EngineType` 枚举收敛为 `{AI, Onnx}`，默认引擎由 Tiny 改为 Onnx。
  - **向后兼容**：旧 `config.ini` 里的 `engine=Tiny` / `engine=Paddle` 与 `paths.tiny_*` / `paths.paddle_*` / `paths.venv_python` 键在 `loadConfig` 中静默忽略/回落 Onnx，不再导致整份配置加载失败；`saveConfig` 不再写回这些键。
  - **UI**：识别页引擎分段与设置页「引擎路径」卡只保留现存引擎；`g_enginePython` 常驻引擎缓存字段移除。

### 新增

- **引擎注册表架构（`core/ocr_engine.{hpp,cpp}`）**：`createOcrEngine` 由硬编码 `switch` 改为「名字 → 工厂」注册表（`registerOcrEngine` / `registeredOcrEngines`），core 层不再 include 具体引擎头。接入新引擎只需：实现 `IOcrEngine` → 加 `EngineType` 枚举与名字映射 → 注册工厂 → 加入 `CMakeLists.txt` 的 `OCRQF_ENGINE_SOURCES`（新增的统一引擎源列表，GUI/CLI/HTTP/DLL/bench/测试六个目标共用）。
- **注册表契约测试（`app/session_json_test.cpp` 用例 7）**：钉住「`kEngineNames` 每个名字都已注册工厂、注册表项数与名字表一致」，增删引擎漏注册时 ctest 立刻失败。

### 变更

- `session_json_test` 用例 6 的引擎名断言同步收敛为 `{ai, onnx}`；CLI `--engine` 帮助、HTTP 请求体注释、bench 名字表同步更新，循环上界全部由 `sizeof` 推导。

### 修复

- **HTTP 业务错误响应状态码恒为 200（四接口测试发现）**（`http/http_util.{hpp,cpp}`、`http/main.cpp`）：业务路由（`/ocr`、`/ocr_translate`、`/translate`）的错误响应体里 `error_code` 为 400/500/502，但 HTTP 状态行恒为 `200 OK`——只有协议层错误（非法 JSON、未知路由、令牌）才返回真实状态码，与 [`docs/API_REFERENCE.md`](docs/API_REFERENCE.md) §1.8 声明的契约不符，按状态码判断的客户端会把「缺字段 / 引擎失败 / 翻译失败」误判为成功。新增 `hu::statusLineFor()`：从错误体提取 `error_code` 映射为对应状态行（400/401/404/413/500/502/503，非常见 4xx/5xx 码原样透出，越界码不篡改），在响应发送处统一套用；成功体与协议层已显式设码的响应原样通过。`http_util_test` 新增 10 条 `statusLineFor` 断言（126/126），端到端复测：缺字段/非法引擎/缺 text → 400，llamacpp 翻译失败 → 502，正常识别/翻译/health → 200。

## [v1.0.4] - 2026-12-08

### 新增

- **重启后旧实例未退出 + 单实例控制加固（用户报告）**（`app/instance_control.{hpp,cpp}`、`app/ui/ui_flow.cpp`、`app/main.cpp`）：点重启按钮后新实例已启动但旧实例未关闭，导致多个程序同时运行。根因（读 SDK 源码确认）：`app::shutdown()` **只停服务不退出进程**（`eui/detail/dsl_app_impl.h:382` 仅做 async/shutdownHandler/dslRuntime/network 四项 shutdown），`eui_app_run` 主循环仍阻塞在 `glfwWaitEvents`，旧进程窗口/托盘/进程全部残留。修复：`restartApp` 末尾改 `ExitProcess(0)`，新进程启动失败时不退出（回退保持当前实例）。单实例逻辑从 `main.cpp` 拆出为独立模块（不依赖 EUI-NEO，可单测），三层判定：① 重启交信号事件（`Local\OCR_QF_RestartHandoff`，**auto-reset**）置位 → 新进程接管互斥体继续启动；② `EnumWindows` 枚举到标题前缀 `OCR QF` 的活窗口 → 激活它（覆盖托盘隐藏态/最小化/失焦，`FlashWindowEx` 兜底前台锁定）并退出；③ 互斥体残影 → 接管。踩坑两枚：`Global\` 命名事件需 `SeCreateGlobalPrivilege`（普通进程 `CreateEventW` 返回 `ERROR_PATH_NOT_FOUND=3`），改 `Local\`（重启在同一会话内）；交信号事件必须自动复位（`bManualReset=FALSE`），手动复位会让信号长期挂起、后续手动启动被误判成重启交接而绕过活实例检查。新增 `instance_control_test`（19 断言），ctest 15/15 → 16/16。
- **CI（GitHub Actions，`.github/workflows/ci.yml`）**：`windows-latest` + MSVC x64，配置 → `--target tests` 编译 13 个测试目标 → `ctest --output-on-failure` → 再做一次干净全量编译并抓取 `/W4` 警告（自有代码警告数 > 0 即失败，排除第三方 `clipper.cpp`）。触发条件为 push / PR 到 `main` 与 `workflow_dispatch`。**已知缺口**：GUI 目标不参与 CI 回归（见下条），`app/` 下的编译错误须靠本地构建发现；核心逻辑（21k 行中的绝大部分）已被完整覆盖。
- **GUI 构建开关 `OCRQF_BUILD_GUI`**（`CMakeLists.txt`）：GUI 目标 `OCR_qf` 是全项目**唯一**依赖 EUI-NEO 的目标（`eui_neo_configure_app`），但 `find_package` 在 configure 阶段即生效——SDK 缺失时整个工程无法配置，CI runner 上拿不到这个 28MB 的私有 SDK，测试也就跑不起来。故把 GUI 构建做成开关：**默认 `ON`**（本机构建行为不变）；无 SDK 的环境传 `-DOCRQF_BUILD_GUI=OFF` 即跳过 `find_package` 与整个 GUI 目标块，只构建 `core` + `engines` 相关的 cli/http/dll/bench/13 个测试。开关为 `ON` 却找不到 SDK 时**按 `REQUIRED` 显式失败**而非静默跳过——否则会产出一个「没有 GUI 的可执行文件」，比直接报错更难排查。配套新增 `tests` 聚合目标（`add_custom_target(tests DEPENDS ...)`，一次编译全部 13 个测试可执行文件，与 `ctest` 分工：目标只管编译、ctest 只管运行），CI 与本地都可用 `cmake --build build --target tests`。
- **HTTP 令牌支持文件与环境变量（S3）**（`http/main.cpp`）：Windows 下 Process Explorer / `GetProcessImageFileName` 等工具都能看到进程的**完整命令行**，`--token <t>` 等于把令牌暴露给同机任何能列进程的用户。新增两种不暴露令牌的传参途径，优先级链（高 → 低）为 `--token-file <p>`（读文件、去首尾空白）> 环境变量 `OCR_QF_HTTP_TOKEN` > `--token <t>`（会出现在命令行，仅临时调试）> `config.ini` 的 `external.http.token`。`ServerConfig` 新增 `tokenSource` 字段，**启动日志只打印令牌来源、不打印令牌本身**；环境变量经 `_dupenv_s` + RAII 包装读取（`getenv` 在 `/W4` 下触发 C4996）。令牌文件读取失败与短令牌（< 8 位）均退出码 2。完整契约见 [`docs/API_REFERENCE.md`](docs/API_REFERENCE.md) §1.1。

### 修复

- **设置页数值输入闪退（用户报告）**（`app/ui/ui_widgets.hpp`、`app/ui/settings_input.hpp`、`app/ui/ui_settings_page.cpp`）：设置页三个数值输入框（分块块大小 / 二次识别阈值 / 推理线程数）里输入或删除原有数字即闪退，重启后配置回到默认值。根因**不是**解析异常（初判 `std::stoi` 空串抛 `invalid_argument`，写最小复现实测 `catch(...)` 能接住，已排除），而是**悬垂引用**：EUI-NEO 是 retained-mode，`onChange` 存进 `Element` 后跨帧存活（SDK `components/input.h:115` 仅 `std::move` 保存回调，无生命周期约束），而 `addClampedInput` 按引用捕获了两个栈上对象——`field` 指向 `compose()` 里 `snapshotState(st)` 的局部快照 `rs`（`main.cpp:251`，帧结束即析构），`ctx` 本身也是 `renderSettingsPage` 的栈上临时对象；用户真正敲键盘时早已离开注册回调的那一帧，回调读写已释放的栈内存。现改为：`addClampedInput` 签名由 `T& field` 改为 getter/setter 函数指针，回调 `[st, getter, setter, parseFn, clampFn]` **全按值捕获**，字段访问经 `ctx.st`（`AppState*`，活在 `Ui::StateStore`，跨帧稳定）间接寻址。顺带修逻辑顺序——原 `saveConfig` 在 `try` 之外，解析失败也会白写一次盘，现移入成功分支。钳制逻辑抽为纯函数头 `app/ui/settings_input.hpp`（**不含 SDK 依赖**，故可进 ctest），新增 `settings_input_test` 10 组断言：空串/非数字/越界钳制、`0` 的「关闭 / 自动」语义、getter 与 setter 指向同一字段、与 `saveConfig` 的 round-trip 一致性。ctest 13/13 → 14/14。
- **GUI 忙碌反馈缺失与重启竞态（I1/I2）**（`app/ui/`）：识别进行中三个功能按钮未禁用、状态行无任何「正在处理」提示，用户会重复点击；重启则可能在识别中途打断 worker。现识别页三按钮在 busy 时禁用，状态行 busy 时前置 spinner 图标（`0xF110`）+ 强调色（`icon(0)` 会覆盖文本，故用条件构建而非固定图标位）；`restartApp()` 开头检查 `g_busy`，识别进行中拒绝重启并提示，设置页重启按钮 busy 时禁用。
- **机器相关硬编码回退移除（I3）**：`venv_python` 的回退路径原为写死的绝对路径，换机即失效。现统一走 `cli::resolveVenvPython()`（`core/cli_utils.*`，内置运行时优先，缺失则留空），GUI `loadConfig`（`app/ui/ui_state.cpp`）与 `core/session` 共用同一解析。
- **配置落盘防抖（I4）**（`ConfigSaveDebouncer`）：设置页滑块与外部入口输入框每次 onChange 都同步 `saveConfig` 落盘，拖动滑块会连续写盘数十次。新增 300ms 静默期防抖器（最后一次请求必定落盘，`validateConfig` 兜底），设置页 4 个滑块与外部入口输入框改走 `requestConfigSave`，`restartApp` 前 `flushConfigSave` 兜底。实现中修掉三轮死锁：① `flushRequested_` 参与静默期谓词导致 deadline 被无限重置；② 合并落盘时 `doneSeq_` 只 +1 追不上 `requestSeq_`；③ `doneSeq_` 推进须在 `saveConfig` **之后**（保证 flush 返回即数据已落盘），并持锁 notify、`saveConfig` 包 try/catch 防异常杀死 worker。
- **窗口最小尺寸（L1）**：`dslAppConfig` 增加 `cfg.minWindowSize(520, 380)`——低于此值卡片 `inW` 会变负、性能磁贴与导航按钮宽度变负，用户看到不可用界面；520×380 是能容纳窄屏侧边栏（64）+ 卡片内容（含 16px 内缩）的最小合理值。
- **网络错误可诊断性**（`engines/translate/translators.cpp`、`engines/ai/ai_engine.cpp`）：WinHTTP 失败原本只回「HTTP 请求失败或超时」这类笼统文案，DNS 解析失败、TLS 证书被拒、连接被重置、超时在用户看来完全一样，无法自助排错。现所有 WinHTTP 失败点都附带 `GetLastError()` 的 `ERROR_WINHTTP_*` 码（如 `WinHttpConnect 失败（WinHTTP 错误码 12002）`）。`httpRequest` 通过可选 out 参数 `DWORD* errCode` 传出，不改返回类型，既有调用点控制流零变化。
- **CTC 解码吞掉连续重复字符（严重）**（`core/ctc_decode.hpp`）：此前 blank 步只 `continue` 而**不重置** `prev`，导致「字符 + blank + 同一字符」被误判为相邻重复而合并。模型对 `888` 的典型输出是 `8 blank 8 blank 8`，三个 8 因此被吞成 `QingFan8`；`777777` 六个 7 被吞成 `7`。修正为与 PaddleOCR 官方 `CTCDecoder` 一致的 `last_idx` 语义——blank 同样写入 `last_idx`，从而 `a blank a → "aa"`。端到端验证：`QingFan888` / `777777` / `aaa bbb` 三张生成图修复前分别输出 `QingFan8` / `7` / `a b`，修复后全部正确。新增回归用例 `ctc_decode_test` case15~18（888/777777 场景、混合串、无 blank 直接重复仍合并），单测由 14 例增至 18 例；原 case5/case12 锁定的是错误行为，已同步更正期望值。新增测试图生成工具 `make_repeat_test_img`。
- **安全/可靠性三项（P0）**：paddle/tiny 引擎 `readLine` 改为进程句柄超时读取（新增 `core/pipe_reader.*`，init 120s / recognize 60s 超时即 `stop()`），子进程卡死不再永久阻塞；TLS 默认严格校验，仅 `security.allow_invalid_cert=1` 且目标为 HTTPS 时放宽；`OcrSession` 配置分层，请求级覆盖经 `const AppConfig*` 传入，删除 HTTP/DLL 每请求 `setConfig` 全量覆盖，消除并发配置串扰。
- **清理四项（P2）**：`config.ini` 含 API key 移出 git 跟踪（保留 `config.example.ini` 模板）；`base64Encode`/`appendUtf8`/`utf8ToWide` 抽取为 `core/pipe_utils.*`，删除四处重复实现（约 600 行）；det 归一化改为 `cv::split` + `convertTo` 仿射预计算 + `memcpy` 平面写入（向量化）；CLI/DLL 版本号改用单一来源 `kAppVersion`。
- **HTTP 外壳三项 P0**（`core/json_parse.*`、`http/main.cpp`）：
  - **`jsonField` 子串误命中**：旧实现用纯子串匹配，字段名互为子串时误命中（如查 `port` 会命中 `import`）。新实现只认「处于对象键位置」的键，深度上限 8 层防御畸形输入。
  - **`Content-Length` UB 与 `recvAll` 返回值**：`contentLength` 改三态返回（`-1` 缺失 / `-2` 非法 / `>=0` 合法），严格数字校验并拒绝负值、非数字与超 16MB；`recvAll` 只有「按声明长度收满」才返回 true。同时修掉 `findHeaderLineStart` 用精确 `find` 导致大小写不敏感匹配失效的 bug。
  - **认证与连接数上限（fail-closed）**：非回环 `bind` 必须配置令牌否则拒绝启动（退出码 2）；令牌经 `X-OCR-QF-Token` 头或 `?token=` 查询串传递，`/health` 与 `OPTIONS` 豁免；并发限流 `kMaxConcurrentConns = 16`，超限立即回 503 并关闭（不排队，排队会放大占用）。同时修掉 `headerValue` 提取值时未在当前行截断的 bug。
- **HTTP 纯函数工具集抽取（T2）**（`http/http_util.{hpp,cpp}`）：`base64Decode` / `parseBody` / `jsonField` / `findHeaderLineStart` / `contentLength` / `headerValue` / `queryParam` / `tokenOk` / `parseRequest` / `jsonError` / `httpResponse` 全部从 `http/main.cpp` 抽出，`main.cpp` 由 715 行减到 462 行，只保留 socket 读写 / 路由分发 / 主循环。此前这些逻辑只能手工 curl 验证，现由 `http_util_test` 一键回归。附带 **CORS 预检头补齐（S1）**：`httpResponse` 新增 `Access-Control-Allow-Methods` / `Allow-Headers` / `Max-Age`——此前 OPTIONS 预检缺这些头，浏览器会拦截带自定义头的跨域 POST。
- **JSON 双轨制收敛（M1 + C3）**：新增 `core/json_extract.{hpp,cpp}`（`jsonExtractString` / `jsonExtractNumber` / `jsonExtractArray` / `jsonParseBlocks`），收敛 `ai_engine::jsonString`、`translators::jsonGetString/Number`、`tiny_engine` 与 `paddle_engine` 的四个同名函数——实际是**四处重复**（原报告漏计 tiny），净删 237 行。与 `core/json_parse.hpp` 分工明确：`json_parse` 面向用户输入 / HTTP 请求体（严格键位置、拒绝非法 JSON），`json_extract` 面向己方协议响应（AI vision / MyMemory / PaddleOCR-json 子进程），宽松提取、容错优先。另 `json_parse` 对字面量与数字增加语法校验（C3）。
  - **顺手修复既有 bug**：`jsonParseBlocks` 的 `box` 解析旧实现用 `obj[q+1] == '['` 判断内层点，只命中第一个点（外层 `[` 后紧跟内层 `[`），后续 `[x,y]` 因前一字符是 `,` 或 `]` 被跳过 → **bbox 退化为单点**。现改为先定位 box 数组配对 `]`，再逐个解析内层 `[x,y]` 取外接矩形。影响 tiny/paddle 引擎的块坐标（下游 `sortInReadingOrder` / `block_dedup` / UI 渲染均依赖 w/h）。
- **base64 解码拦截构造输入（S2）**（`http/http_util.cpp`）：`base64Decode` 对非法字符一律静默跳过，恶意构造的输入（16MB 请求体塞满非法字符）会让调用方白烧一遍解码 CPU，最终只得到空或残缺结果。新增 `base64LooksMalformed()`：非法字符占比 > 50% 判为构造输入（整数式 `(n-valid)*2 > n`，避免浮点比较），`base64Decode` 提前返回空。阈值取 50% 是刻意宽松——合法 base64 的 `=` 填充与 MIME 换行都会被 `val()` 判为非法，太紧会误杀。
- **URL 端口范围校验（C5）**（新增 `core/url_utils.hpp`，header-only）：`translators.cpp` 与 `ai_engine.cpp` 各有一份 `parseUrl`，端口都是 `atoi` 后直接 `static_cast<INTERNET_PORT>`（`unsigned short`）——配置 `local_http_url=http://host:99999/` 时 `atoi` 返回 99999，截断为 34463 后连到错误地址且**无任何提示**。新增 `splitUrl` / `parseUrlPort`（严格校验 1~65535，非数字/前导零/越界判非法返回 0）/ `urlPort`（在 authority 段内找冒号，避免路径带 `:` 误取），两处消费点改用 `url::urlPort`，非法回落默认端口（http 80 / https 443）。顺带完成 M2 的 `parseUrl` 收敛。
- **HTTP 端口格式校验（C2）**（`config/app_config.*` + `http/main.cpp`）：`external_http_port` 存为字符串（UI 输入框绑定），`http/main.cpp` 用 `atoi` 解析——写 `external.http.port=abc` 时 `atoi` 返回 0，静默回落默认 8080，用户以为配置生效、实际服务跑在默认端口。新增 `validHttpPort()`（纯数字且 1~65535，拒前导零/负号/空白/越界，与 `core/url_utils.hpp` 的 `parseUrlPort` 同源规则），`validateConfig` 在 load/save 双入口自动钳制为 8080；消费点双保险，检测到非法配置时打印告警「external.http.port 配置非法（'abc'），已回落默认端口 8080」。
- **UI 配置钳制（C1）**（`config/app_config.*`）：`ui.font_size`（10~40）、`ui.toast_duration_sec`（0~10，0 = 不弹）、`ui.toast_font_size_line1` / `ui.toast_font_size`（8~48）纳入 `validateConfig`，与设置页 slider `.range()` 一一对应——手改 config.ini 的越界值（如 `font_size=1000`）在 load 末尾被钳制，`saveConfig` 落盘前兜底。NaN 防护：`std::min/max` 对 NaN 行为不确定，先 `isfinite` 判断，非有限值回落默认（13/3/11/12）。新增 `kClamp*` 常量 6 个，`AppConfig` 字段注释标注合法域。
- **AI 引擎置信度恒为 1.0 导致低置信度警示失效（P1-4）**（`engines/ai/ai_engine.cpp`）：AI 引擎不返回置信度却硬填 1.0，`has_confidence` 永真、黄色警示横幅永不触发。现改为 `confidence = 0.0`（无置信度语义），`session.cpp` 的 `fillConfidence` 见全 0 即置 `has_confidence = false`，UI 同步 `hasConfidence = confidence > 0.0`。
- **llama.cpp 临时文件 ACL 与超时终止时序（P1-2）**：翻译提示词原经临时文件传给子进程，磁盘上留下带 ACL 暴露面的明文；现改经 **stdin** 传递（去掉临时文件）。读循环加超时，终止改「先 `Wait` 5s 再 `TerminateProcess`」防止进程泄漏；输出上限 4MB 保留（防异常进程撑爆内存）。
- **openAiChat JSON 转义不全（P1-3）**：旧实现只转义 `"` 与 `\`，不处理控制字符（换行/制表符会破坏 JSON）。现改用 `cli::jsonStr` 转义所有用户可控字符串。
- **`total_ms` 语义修正（P1-1）**：HTTP 层 `doOcr` 组合路径（识别 + 翻译）的 `total_ms` 原只含识别耗时，现含翻译耗时，与 CLI/DLL 口径一致。
- **HTTP 引擎名校验漏掉 onnx（D1）**：引擎名白名单循环漏了索引 3 的 `onnx`，通过 HTTP 指定 `engine=onnx` 被误判为非法引擎。
- **清零 9 条 `/W4` 警告**（`app/screen_capture.cpp` + `app/tray.cpp`）：全量构建（此前只跑过局部 `--target`，GUI 编译单元从未检查）暴露 9 条——`std::to_string((int)hwnd)` 的指针截断 8 条（C4311/C4302），改为新增的 `hwndStr(HWND)` 经 `uintptr_t` + `%llx` 输出完整十六进制（替换 overlay/hit/fgWin/`m.hwnd` 四处）；`wcsncpy(nii.szTip, kTooltip, 127)` + 手写 `[127] = L'\0'` 改为 `wcsncpy_s(nii.szTip, _countof(nii.szTip), kTooltip, _TRUNCATE)`（跟随 `WIN128` 定义，不再硬编码长度）。修复后全量构建 9 → 0。
- **诊断日志开关与上限（P2-5）**：新增 `core/diag_switch.hpp`（跨层共享开关）与 `diag.enabled` 配置键（默认关），`diag_log.hpp` / `refineDiagLog` 受控；单文件超 2MB 自动轮转为 `.log.1`。
- **pipe_reader 逐字节读取改 4KB 块读取（P2-3）**：语义不变（`\n` 行结束、`\r` 跳过、16MB 上限、超时/EOF 判定）。
- **分块常量单一来源（P2-4）**：`ort_engine.cpp` 的 `kTileMin` / `kTileMax` 改为引用 `config` 的 `kClampTileMin` / `kClampTileMax`，消除两处边界值各写一份的漂移风险。
- **全项目开启 `/W4`（P2-1）**：修复 tiny/paddle 的 C4244（`1e9` → 整数字面量）、删除 `openAiChat` 残留 `prompt` 参数（C4100）、`fopen` → `fopen_s`（C4996）、`getenv` → `_dupenv_s`；`clipper.cpp`（第三方）单独禁用 C4828/C4456。

### 重构 / 清理

- **GUI 去重（P1-C1/P1-C2）**：抽取 `addClampedInput` 模板（`app/ui/ui_widgets.hpp`，int / float 两个重载），设置页三段重复的「数值输入 + clamp + saveConfig」收口为模板调用；抽取 `readIniBoolEarly` 公共 ini 布尔读取（`config/app_config.*`），`app/main.cpp` 的 `readTrayOnClose` 与 `app/launcher.cpp` 的 `externalEnabled` 共用，消除两份手写 ini 解析。
- **死代码清理**：删除 `countAvailableEngines`、`kAiProviderNames`，简化 `valueColorOverride` 残留分支，删除空目录 `backends/`、`ui/`；主题分段控件改用中文显示名 `uiThemeDisplayNames`（蓝/绿/紫/橙/红/深色），配置键仍用 `uiThemeNames` 英文名。
- **CTest 集成（T1）**（`CMakeLists.txt`）：新增 `enable_testing()`，注册 13 个纯逻辑 / 低依赖测试目标（`reading_order` / `text_fix` / `cli_utils` / `http_util` / `json_extract` / `tile_dedup` / `refine_select` / `block_dedup` / `ctc_decode` / `refine_crop` / `validate_config` / `session_json` / `enhance_crop`）。截图类测试（`capture_*`）依赖真实鼠标输入，不注册 CTest，文档注明手动运行。

### 测试

- 新增 3 个测试目标：`http_util_test`（115 断言，覆盖 HTTP 纯函数工具集 + P0-2/P0-3/S1 回归 + S2 base64 阈值 + C3 JSON 字面量校验）、`json_extract_test`（52 断言，四函数 + 转义还原 + `\uXXXX` + 引号数字 + 嵌套数组 + 块解析与 box 外接矩形）、`cli_utils_test`（20 断言）。
- 断言数按实测增长：`validate_config_test` 52 → **116**（C1 UI 字号/时长钳制 + C2 端口校验 + load/save 全链路，中间经 C1 首轮升至 98）、`http_util_test` 87 → **115**（T2 首轮 87 + S2 阈值 10 条 + C3）、`session_json_test` 31 → **44**（引擎名表项数与枚举项数一致性，D1 回归）。
- 全量 `ctest` **13/13 通过**；全量构建零编译错误、零 `/W4` 警告（GUI 目标的 9 条已清零）。
- 测试文档同步：[`docs/TESTING.md`](docs/TESTING.md) 断言数全部按实际运行值更正（此前 `validate_config` 记 52、`http_util` 记 87、`session_json` 记 31、`ctc_decode` 记 15 等均已过时），并新增 §3.3「CI（GitHub Actions）」小节（步骤表 + 覆盖范围与已知缺口）、§3.1 补 `tests` 聚合目标与 `OCRQF_BUILD_GUI=OFF` 说明、§3.2 补 `ctest` 一键运行与 4 个此前漏记的测试可执行文件、§1 表格补 CTest 注册情况说明。

### 文档

- 新增 [`docs/API_REFERENCE.md`](docs/API_REFERENCE.md)（D1）：HTTP 路由 / DLL 纯 C ABI / CLI 参数的完整契约、错误码、响应 JSON 字段表、令牌四级优先级链、并发模型与 CORS 说明、配置键合法域、常见故障排查表。
- **修正 `docs/API_REFERENCE.md` §5 的描述错误**：原文称 `external.cli.enabled` / `external.http.enabled`「未生效」是错的——`app/launcher.cpp:159,166` 用 `readIniBoolEarly` 读 exe 同目录 `config.ini`，为假时弹框并 `return 2`。改为「已生效（launcher 转发层）」，并补真实前提：直接调用 `ocr_qf_cli.exe` / `ocr_qf_http.exe` 会绕过 launcher，开关不生效。
- `README.md` / `docs/USAGE_GUIDE.md` / `docs/ARCHITECTURE.md` / `QuickStart.md`：构建章节补 `OCRQF_BUILD_GUI` 开关（含 `ON`/`OFF` 行为表、`EUI_NEO_DIR` 覆盖、`REQUIRED` 显式失败的取舍）与 `tests` 聚合目标、CI 步骤表与已知缺口；USAGE_GUIDE §6.3 命令行表补 `--token-file`，§5.1 补令牌四级优先级链与 `external.http.port` 合法域；README / QuickStart 配置表同步端口与令牌说明；目录树补 `.github/workflows/ci.yml`。
- `config.example.ini` 的 `external.http.token` 注释补 `--token-file` 与环境变量 `OCR_QF_HTTP_TOKEN` 两种传参途径（键本身在 S3 之前的提交中已入库）。

## [v1.0.3] - 2026-12-08

排版纠错与识别准确率优化：阅读顺序排序、段落聚合、低置信度/l1 混淆黄色高亮、onnx 大图分块检测、低置信度二次识别与定向增强预处理；GUI 按职责拆分（main.cpp 1900+ 行 → 7 个模块），新增结果区清空按钮、原文/译文独立折叠、截图遮罩亮度下调、应用重启能力与语义化主题系统。

### 新增

- **识别排版纠错**（`core/types.hpp`）：`OcrResult` 新增 `sortInReadingOrder()`（中线并查集行聚类 → 行内按 x → 行按 y，幂等）与段落聚合拼接 `fullText()`（同行直拼、跨行换行、西文补空格）；新增 `buildSegmented()` 分段渲染（每段带识别块索引，供 UI 按块着色）。四引擎（tiny/paddle/ai/onnx）组装 blocks 后统一调用排序。
- **跨块行合并**：分块检测切开的两半块（中线接近 + 水平有交集）在行重建阶段合并为单块（西文补空格、中文直拼、去除前导空格防双空格），置信度取均值、几何取并集包围盒。
- **低置信度黄色高亮**（`app/ui/`）：平均可信度 < 0.75（`kLowConfidenceThreshold`）或疑似 l/1 混淆时，结果卡顶部黄色警示横幅；原文按 `buildSegmented()` 分段渲染，**仅对问题块**（单块 confidence < 0.75 或 l/1 嫌疑）着警示黄，其余段保持正常色——不再整体变色。
- **l/1 混淆检测**（`core/text_fix.*`）：`looksLikeOneForEll()` 检测「字母间 1」（如 `fu1Text`）；独立数字、版本号、中文语境、首尾 1 均不触发。**只标记不自动替换**（无法确定原图是单个 l 还是被吞的 ll），交 UI 黄色高亮人工审核。
- **onnx 大图分块检测（det tiling）**（`engines/onnx/det_tile.*` + `ort_engine.cpp`）：`det.tile_size > 0` 且图宽/高 > 1200px 时，按块滑窗（重叠 = 块/4）分别过 det，每块以原始分辨率推理（≤960px 跳过二次缩放），偏移映射回原图后 `dedupByIou`（IoU 0.3 贪心 NMS）跨块去重，绕开 det 960px 缩放上限导致的小字漏检。配置项 `det.tile_size`（0=关闭，推荐 512，范围 64~4096），GUI 设置页「引擎路径」卡新增「大图分块检测」开关与块大小输入框（非法输入不写入，超范围钳制）。
- **onnx 低置信度二次识别（rec refine）**（`core/refine_select.hpp` + `ort_engine.cpp`）：首次识别逐块得到行级置信度后，置信度低于阈值（`rec.refine_threshold`，默认 0.75）且 crop 边长 ≥ 20px 的块以块外接矩形为中心放大 2 倍重新 crop 识别；全部低置信块**合并为一次 rec 批处理**（避免逐块调用开销），仅当二次结果**更可信**才替换文本与置信度（几何保留首次值）；高置信块直通零开销，总识别调用 ≤2 次，二次失败静默保留首次结果。配置项 `rec.refine`（默认关）与 `rec.refine_threshold`（0.1~0.99 钳制），GUI 设置页「引擎路径」卡新增「低置信度二次识别」开关与阈值输入框。纯逻辑部分有独立单元测试 `refine_select_test`（16 断言）。
- **低置信块定向增强预处理（rec.enhance）**（`engines/onnx/enhance_crop.hpp` `enhanceCrop()` + `refine_select.hpp` 透传）：二次识别开启后，低置信块放大重 crop 时可选先做「灰度化（BGR2GRAY）→ CLAHE（clipLimit=2.0，8×8 tile 分块直方图均衡）→ GRAY2BGR 回 3 通道」增强再进 rec，模型输入形状不变，提升模糊/低对比度/光照不均场景的识别准确率；高置信块不受影响（不走二次识别路径），增强不引入额外模型调用。配置项 `rec.enhance`（默认关），GUI 设置页「引擎路径」卡新增「低置信块增强预处理（onnx）」复选框。端到端验证：低对比度测试图（`tools/make_lowcontrast_img` 生成，灰字浅底+噪声）上，二次识别 `oCR_qf enhance test line` 误识块由「不替换」变为「更可信替换」。纯逻辑部分有独立单元测试 `enhance_crop_test`（9 断言）。
- **onnx 分块检测文本级去重**（`core/block_dedup.hpp` + `ort_engine.cpp`）：`dedupByIou` 只消解「框重叠」的重复检出；分块边界把同一行文字切开时，两块可能各自检出并 rec 出**不重叠但文本相近**的框（IoU=0，NMS 漏网）。新增 `dedupByText`（仅分块路径、refine 之后执行）按「文本相同（空白归一化）+ 几何近似（中心距离 < max(w,h)×0.8）」合并，保留置信度高/文本更长者；空文本不参与，返回下标按原顺序。纯逻辑部分有独立单元测试 `block_dedup_test`（29 断言）。
- **ORT 会话选项调优**（`ort_engine.cpp` + `app_config.*`）：start() 中新增 `SetIntraOpNumThreads`（`rec.intra_threads`，0=自动/物理核数，1~256）、`SetSessionGraphOptimizationLevel`（`rec.graph_opt`，0=ORT_ALL 默认 / 1=ORT_EXTENDED）与 `EnableMemPattern`（内存模式优化，固定 H=48 的 rec 输入受益）。实测 32 核机器 800×640 图：默认 32 线程 ocr ~381ms，设 4 线程 ~56ms、8 线程 ~49ms（**约 8 倍提速**）；ORT_EXTENDED 对 tiny 模型无收益（保持 0）。GUI 设置页「引擎路径」卡新增「扩展图优化」开关与「推理线程数」输入框（0=自动）。会话选项只在 CreateSession 时生效，**改配置需重启引擎**。
- **onnx 纯逻辑抽取（P2）**：`ort_engine.cpp` 中三块无 ORT/UI 依赖的纯逻辑抽为独立头文件并配独立测试——`core/ctc_decode.hpp`（CTC 解码：blank/相邻重复合并/置信度均值，`ctc_decode_test` 15 断言）、`core/refine_crop.hpp`（二次识别放大裁剪矩形几何，`refine_crop_test` 12 断言）、`engines/onnx/enhance_crop.hpp`（见上条）。行为零变化，引擎内只留转发。
- **GUI 代码拆分**（`app/ui/`）：原 `app/main.cpp` 1900+ 行按职责拆为 7 个文件——`ui_state`（状态/锁/引擎缓存/配置）、`ui_flow`（runFlow/doWork/剪贴板/Toast/刷新线程）、`ui_names`（名称表）、`ui_widgets`（卡片/ⓘ 提示/输入框/复选框）、`ui_recognize_page`（识别页）、`ui_settings_page`（设置页）、`ui_external_page`（外部入口页）；`main.cpp` 仅保留入口 + compose 骨架 + 侧边栏（约 325 行）。页面渲染统一 `renderXxxPage(ui, rs, live, style, inW)` 接口，跨线程规则与拆分前一致。
- **配置校验集中化（validateConfig）**（`config/app_config.*`）：新增 `validateConfig(AppConfig&)` 统一钳制全部数值范围（`det.tile_size` 0/64~4096、`rec.refine_threshold` 0.1~0.99、`rec.intra_threads` 0/1~256、`rec.graph_opt` 0/1、`ui.font_size`/`toast_*` 等），`loadConfig` 末尾与 `saveConfig` 落盘前各调用一次——GUI onChange 路径与 CLI/HTTP/DLL 读配置路径共用同一套钳制规则，config.ini 永远合法；设置页手动 onChange（块大小/阈值/线程数）改调统一 clamp 函数，消除重复的边界逻辑。纯逻辑部分有独立单元测试 `validate_config_test`（52 断言，含 loadConfig 越界回落与 saveConfig 落盘钳制）。
- **结果区「清空」按钮**（`app/ui/ui_recognize_page.cpp`）：复制按钮行由 2 个等分（`halfW`）改为 3 个等分（`thirdW = (inW - 2*btnGap)/3`，字号 14→13），新增「清空」（图标 `0xF1F8`，中性主题）。点击清空 `originalText` / `translatedText` / `blocks` / `segs` / `confidence` / `hasConfidence` / `lowConfidence` / `lOneSuspect` / `translationOk` 与五个耗时字段，并重置折叠状态，状态栏置「已清空识别结果」；性能磁贴归零后显示 `—`。
- **原文 / 译文独立折叠展开**（`app/ui/ui_recognize_page.cpp` + `ui_state.*`）：`AppState` / `RenderState` 各新增 `collapseOrig` / `collapseTrans`（`snapshotState()` 同步）。原文与译文各改为「标签行（`── 原文 ──` + 右侧 `btn_fold_orig` / `btn_fold_trans`，56×24）+ 内容区」结构，折叠时仅隐藏内容区、标签行保留；两区块互不影响，清空结果时一并复位为展开。
- **截图遮罩变暗程度下调**（`app/screen_capture.cpp`）：暗化系数 `kDim` 由 100（≈0.39 亮度）提升至 150（≈0.59 亮度），选区外区域按 `kDim/255` 等比压暗三通道（不改色彩比例）。保留「选区明亮、选区外变暗」的对比语义，同时框选取景时能看清周围内容。
- **应用重启**（`app/ui/ui_flow.*` `restartApp()` + `app/main.cpp` `releaseInstanceMutex()` + `app/tray.cpp` + `app/ui/ui_settings_page.cpp`）：设置页末尾新增「应用」卡（`card_app`）含「重启」按钮（`btn_restart`，图标 `0xF021`）；系统托盘右键菜单由「显示 / 退出」改为「**显示 / 重启 / 退出**」。重启流程：保存配置（`saveConfig` 落盘）→ 关闭常驻 OCR 引擎（释放模型内存）→ 释放单实例互斥体（`CloseHandle`，命名互斥体最后一个句柄关闭即销毁）→ `CreateProcess` 启动新进程（`--gui`）→ `app::shutdown()` 退出旧进程。关键时序：互斥体释放必须先于启动新进程，否则新进程会误判「已有实例」而激活旧窗口后自杀；互斥体释放后新进程走「新实例」分支正常启动，不执行窗口枚举，故旧窗口残留不影响。用于让仅重启生效的会话级设置（`rec.intra_threads` / `rec.graph_opt` / `det.tile_size`）重新加载。
- **托盘重启请求通道**（`app/tray.cpp`）：SDK 内置托盘菜单（`eui_neo.lib` 硬编码 "Show"/"Exit"）无法定制，项目已用自写 Win32 托盘（`app/tray.cpp` shadow `eui_tray_*` C 桥接）接管。新增 `g_restartRequested` atomic 标志与 `eui_tray_consume_restart_requested()` / `eui_tray_peek_restart_requested()` 两个自定义 C 桥接：托盘窗口过程置位，刷新线程 peek 驱动 `requestUpdate`，compose（UI 线程）consume 并调 `restartApp()`——绕开 SDK 主循环只认 Show/Exit 的限制，且保证重启在 UI 线程执行。
- **识别成功提示弹窗总开关 + 设置页「识别后行为」卡**（`config/app_config.*` + `app/ui/ui_flow.cpp` + `app/ui/ui_settings_page.cpp`）：新增 `ui.toast_enabled`（`AppConfig::toast_enabled`，默认开）——开启保持原有「识别并自动复制成功后弹提示框」逻辑，关闭则不再弹出（弹窗判定从 `toast_duration_sec > 0` 增加 `toast_enabled` 条件；旧配置无此键时默认开启，行为与升级前一致）。设置页同步重排：新建「识别后行为」卡（`card_after_recognize`），把「识别后自动复制」从「翻译参数」卡、「提示弹窗持续时长 / 两行字号」三个滑块从「界面」卡移入，并新增「复制成功提示弹窗」开关（`chk_toast_enabled`）——识别 → 复制 → 提示一条链路的选项集中一处，归类清晰一致。
- **语义化主题系统**（`app/ui/ui_theme.{hpp,cpp}` + `config/app_config.*` + `app/main.cpp` + `app/ui/ui_settings_page.cpp` + `app/ui/ui_flow.cpp`）：新增 6 套主流配色主题（`Blue` 蓝默认 / `Green` 绿 / `Purple` 紫 / `Orange` 橙 / `Red` 红 / `Dark` 深色），把散落在 compose / 各页面的硬编码颜色统一为语义化主题配置（`UiTheme{ UiPalette palette; ThemeColor accent; ThemeColor warn; ToastColors toast; }`）。设置页「界面」卡新增主题分段控件（`seg_theme`），切换即时生效（写 `cfg.ui_theme` + `saveConfig` + `requestUpdate`），只改颜色、不改布局与交互；各主题文字与背景对比度满足 WCAG AA（≥4.5:1）。「复制成功」提示弹窗配色由主题导出（`ToastColors`），随主题自动适配。**关键设计**：`ui_theme.hpp` 不依赖 SDK 头（用应用自有 `ThemeColor`/`UiPalette` 承载颜色），彻底规避 Windows SDK `rpcndr.h` 的 `#define small char` 宏污染 SDK `theme.h` 的 `float small` 字段（C2632）；需要 SDK 类型的翻译单元统一「先 `eui_neo.h` 后 `<windows.h>`」的包含顺序（`ui_widgets.hpp` 显式包含 SDK 头并置于 `ui_state.hpp` 之前）。配置项 `ui.theme`（默认 `Blue`，旧配置无此键时回落蓝色）。
- **主题配色重做（配色依据 + WCAG 全量校验）**（`app/ui/ui_theme.cpp` + `tools/palette_check.py`）：按色彩层级原则重做 6 套主题配色——① 主辅点三级（60-30-10）：主色为大面积低饱和中性底（背景/表面带 2-3% 主题色相偏移，如蓝「深夜蓝」#11141A/#1C212A、绿「浅苔绿」、紫「浅雾紫」、橙「暖砂橙」、红「浅绯红」、Dark「中性石墨」），辅色为 primary 填充与 accent 文字强调（同色相家族派生），点缀为 warn；② 明度阶梯：暗色主题背景最暗、表面亮约 8-10% 亮度、hover/active 逐档提亮（靠明度差建层次，暗色下阴影不可见），浅色主题表面纯白、背景浅灰、hover/active 逐级加深；③ 饱和度控制：底低饱和、彩色中等饱和，accent 暗色提亮/浅色压暗；④ 修正旧版两处对比度不达标——浅色主题警示文字（琥珀黄在横幅底仅 1.5:1 → 暗琥珀 (146,84,4) 4.8:1）、橙色主题填充与强调色（accent 4.6:1 → 焦橙 (166,74,6) 5.8:1）；新增 `tools/palette_check.py` 以 WCAG 相对亮度法逐对校验（文字/表面、accent/表面、primary/白字、warn/横幅底全部 ≥4.5:1）。纯配色数据变更，功能逻辑零变化。
- **界面视觉层级收敛 + 布局呼吸空间**（`app/main.cpp` + `app/ui/ui_widgets.cpp` + `app/ui/ui_recognize_page.cpp` + `CMakeLists.txt` + `assets/fonts/msyh.ttc`）：参照 Umi-OCR「标签中性、颜色只给交互态」原则收敛视觉层级并修复贴边——① 全局默认字体由「优设标题黑」艺术字体切换为**微软雅黑**（`assets/msyh.ttc`，CMake POST_BUILD 拷贝），消除全界面美术体观感；② 卡片标题/引擎徽章/性能指标数值由强调色改为中性文字色，强调色只保留给分段选中/主按钮/品牌图标；③ 卡片内边距 `spacing.large`(20)→`spacing.content`(12)、侧边栏 188→168、主区边距 18→16、内容限宽 760→820，900 窗口下卡片内容区由约 596px 增至约 676px；④ **关键修复**：`main.cpp` 的 `inW = contentW - 2*spacing.large` 同步改为 `spacing.content`——旧值 20 与卡片实际 padding 12 不一致，导致卡片内容比卡片宽 16px、贴边溢出（「距离一点没有间隔」的根因）；⑤ 侧边栏去边框、主标题 20/700→18/600。功能逻辑零变化。
- **测试**：新增 `reading_order_test`（19 断言）、`text_fix_test`（11 断言）、`tile_dedup_test`（22 断言）、`refine_select_test`（16 断言）、`block_dedup_test`（29 断言）、`validate_config_test`（52 断言）、`ctc_decode_test`（15 断言）、`refine_crop_test`（12 断言）、`enhance_crop_test`（9 断言）、`capture_cancel_test`（截图取消 2 场景）；全部 PASS。

### 修复

- `fullText` 换行分支曾丢失块文本（只加 `\n` 未追加块文本），已修复。
- 行合并初版用原始块导致文本错乱、误杀西文词间小 gap、双空格等问题，逐一定位修复（行内独立 `rowOut`、中线距判定、去前导空格）。
- `det_tile_test` 缺 `<cmath>`、`ort_engine.hpp` 前向声明漏 `TileRect`、rec 段 `st` 声明被移走等编译问题逐一修复。
- 测试目标漏配 `/utf-8` 导致 MSVC 按 GBK 读坏中文字面量：全部测试目标补 `/utf-8`，期望值改用显式字节数组。

### 文档

- 新增 `docs/ARCHITECTURE.md`（分层架构 / GUI 模块 / 数据流 / 线程模型 / 关键常量）与 `docs/TESTING.md`（单元测试清单与运行方式）。
- 更新 `README.md` / `docs/USAGE_GUIDE.md` / `QuickStart.md` / `engines/onnx/README.md`：配置表补 `det.tile_size` 与 `ui.tray_on_close`、目录结构同步 `app/ui/` 拆分、QuickStart 修正退出码表与 CLI/HTTP/DLL 示例、onnx README 补分块检测章节。
- 结果区交互文档同步：`README.md`（功能特性 + 目录树 + 识别结果卡片说明）、`docs/ARCHITECTURE.md`（§6.3 GUI 阈值补 `kDim` 暗化系数）、`docs/USAGE_GUIDE.md`（§3.2 界面布局结果卡 / 执行卡、§3.3 交互流程）。
- **文档结构精简**：删除与 `USAGE_GUIDE.md` 内容高度重复的 4 份分任务文档（`INTEGRATION_GUIDE.md` / `CLI_USAGE.md` / `HTTP_API_USAGE.md` / `DLL_USAGE.md`），`USAGE_GUIDE.md` 成为唯一权威使用文档（架构细节指向 `ARCHITECTURE.md`），全仓库引用链接同步更新。
- `config.ini` 补 `det.tile_size`、`rec.refine`、`rec.refine_threshold`、`rec.enhance`、`rec.intra_threads`、`rec.graph_opt` 注释键。
- **文档一致性修订**：删除已执行完毕的重构计划 `docs/REFACTOR_PLAN.md` 与上游 Umi-OCR 的 `engines/paddle/README.md`（与本项目无关）；`QuickStart.md` 标题去版本号、目录树去除重复项并补 `vcruntime140.dll`/`msvcp140.dll`；`docs/TESTING.md` 补 `ctc_decode_test` / `refine_crop_test` / `enhance_crop_test` 条目与 `ocr_qf_dll_test` 的 `capture_phys_out.bmp` 运行前置说明；断言数按实际运行值统一（19/11/22/16/29/52/15/12/9）；设置页卡片名称统一为「引擎路径」卡；`docs/ARCHITECTURE.md` 构建目标表补 `validate_config_test` / `make_lowcontrast_img`，§3.3 补应用重启时序；`docs/USAGE_GUIDE.md` 性能表补 `ai` 引擎、目录树补 `ctc_decode.hpp` / `refine_crop.hpp` / `enhance_crop.hpp`、§11 补 `QuickStart.md` 链接；`engines/onnx/README.md` 依赖表补三个纯逻辑头文件、§3.3 CTC 解码描述与实际实现对齐（blank 列 0、不重置 prev）。
- **主题系统文档同步**：`README.md`（功能特性补「界面主题」段 + 目录树补 `ui_theme.*` + 配置表补 `ui.theme`）、`docs/USAGE_GUIDE.md`（§3.2 设置页「界面」卡补主题切换 + 配置表补 `ui.theme`）、`docs/ARCHITECTURE.md`（§3.1 模块表补 `ui_theme.*` + 新增 §3.4 语义化主题系统：数据结构 / SDK 解耦设计 / 包含顺序约定 / 类型转换 / toast 适配）、`config.ini` 补 `ui.theme` 注释键。

## [v1.0.2] - 2026-12-06

自写 Win32 系统托盘（中文菜单、左键恢复）、单实例互斥体，并修复悬停 ⓘ 提示的三个缺陷（图标缺圆点、悬停不生效、tooltip 被遮挡）。

### 新增

- **系统托盘（关闭时最小化到托盘）**：点窗口「X」不再直接退出，而是缩进系统托盘（通知区域）；仅托盘右键「退出」才真正退出。
  - 新增配置项 `ui.tray_on_close`（默认开启），设置页「界面」卡新增「关闭时最小化到系统托盘」复选框。
  - `dslAppConfig()` 启动时读取该开关决定是否启用托盘；关闭则点「X」直接退出（无托盘）。
  - 托盘图标复用窗口图标 `assets/icon.png`。
  - 开关在下次启动时生效（SDK 在窗口/托盘初始化前读取）。

#### 自写 Win32 托盘（替换 SDK 内置托盘）

SDK 内置托盘的菜单文本（"Show"/"Exit"）与双击行为都硬编码在预编译库 `eui_neo.lib` 里，无法直接修改（双击无响应、菜单为英文）。新增 `app/tray.cpp`，自写 Win32 `NOTIFYICON` 托盘，并在 **C 桥接层**（`eui_tray_*`）shadow 掉 `eui_neo.lib` 的内置实现——`app_main.cpp` 的「点 X → 缩进托盘」「收到 show → 恢复窗口」逻辑完全不动，只是底层实现换成自写版本。

- **右键菜单中文化**：`显示` / `退出`（替代内置英文 `Show` / `Exit`）。
- **左键单击托盘图标恢复窗口**：处理 `WM_LBUTTONUP`（双击同样触发）。
- **关键修复**：`Shell_NotifyIcon` 未设置 `NIF_MESSAGE` 时鼠标事件不会投递到窗口过程（导致右键菜单与单击/双击全部失效）。改用规范的 `NIF_MESSAGE` + `uCallbackMessage` 回调模式后，鼠标事件正常到达。
- 图标加载 `assets/icon.png`（相对 exe 目录解析），失败回退系统默认图标，保证托盘始终可见。
- 验证：构建通过且无 LNK2005（`platform.obj` 的 C++ wrapper 与自写 C 桥接分属不同对象，无符号冲突）；exe 中含中文菜单字符串「显示」/「退出」，SDK 内置英文 `Show`/`Exit` 字符串已不在 exe 中，确认自写托盘接管。

- **单实例（禁止重复启动）**：修复「再次启动 OCR_qf.exe 会开出第二个窗口」的问题，保证全局唯一实例：
  - 在 `dslAppConfig()`（SDK 在窗口/托盘初始化前调用，是最早可控注入点）中用 Win32 **命名互斥体** `Local\OCR_QF_SingleInstance` 检测是否已有实例在运行。
  - 若已有实例：用 `EnumWindows` 按窗口标题前缀 `OCR QF` 找到其窗口（窗口标题可能带 ` - N FPS` 后缀，故前缀匹配），`ShowWindow(SW_RESTORE)` + `SetForegroundWindow` 激活后，新进程 `ExitProcess(0)` 退出，不产生第二个窗口。
  - 新实例保留互斥体句柄（随进程结束自动释放），正常启动。
  - 实测：第 1 实例驻留；第 2 实例启动后立即退出（exit=0），进程数始终为 1。

### 修复

- **悬停 ⓘ 提示修复（`app/main.cpp` 的 `addInfo`）**：
  1. **图标缺圆点**：ⓘ 原先只画圆环（`border`），看起来是空 O。新增 `id+".info.dot"` 实心圆（3.2px，圆环内下方），构成标准 ⓘ（圆环+圆点）；圆环尺寸 14px → 16px。
  2. **悬停不生效**：ⓘ 圆环原先只有透明填充 + `interactive(true)`，无状态色 → `hasStateColors` 为 false → SDK `hoverBlend` 恒为 0 → `hoverOpacityFrom` 驱动的 tooltip 永不显示。圆环改用 `.states(idle/hover/pressed)`（正常透明 / 悬停淡色 / 按下更浓），`hasStateColors` 置位后 `hoverBlend` 正常动画，悬停淡入、移出淡出。
  3. **tooltip 层级被遮挡**：各行 tooltip 若同 zIndex，`stable_sort` 保持文档序，行 N 的 tooltip 会被下一行文字盖住。改为递减计数器（首个 2000，逐个 -1）：文档序越靠前的行 zIndex 越高，行 N 的 tooltip 永远画在后续行之后；`subtreeMaxZIndex` 沿非 stackingContext 父链传播到 scroll 的 `.content` 层，tooltip 可盖过后续卡片。SDK 无布局坐标查询 API，故不采用顶层 overlay + 绝对定位（需硬编码 Y，脆弱）。
  - 覆盖项：源语言、目标语言、识别后自动复制、执行翻译、关闭时最小化到系统托盘、onnxruntime.dll 路径、监听端口、绑定地址（共 8 处）。

- **引擎路径不再污染 config.ini（`app/main.cpp` / `config/app_config.cpp`）**：
  - 原先 `loadConfig` 把 6 个引擎路径（`tiny_worker` / `tiny_model_dir` / `paddle_exe` / `paddle_model_dir` / `onnx_model_dir` / `onnx_runtime`）解析成绝对路径存进 `cfg`，设置框显示绝对值，且 `saveConfig` 改任意一项都会把绝对路径写回 config.ini，破坏出厂相对值、导致目录搬迁后找不到模型。
  - 修复：`cfg` 保留**原始相对值**；新增 `resolvedEnginePaths()` 在真正需要绝对路径处（`engineAvailable` 检测、`doWork` 启动引擎）临时解析。UI 显示与 `saveConfig` 回写都用原始值，config.ini 永不被绝对路径污染，可移植。
  - `venv_python` 例外：本质是机器相关的绝对路径（内置运行时或外部 venv），保留解析。CLI/HTTP/DLL（`core/session.cpp`）只解析内存副本、不调 `saveConfig`，不受影响。
  - 已恢复被污染的 release `config.ini`，重构建 `OCR_qf.exe` 并重打包主 zip。
  - 详见 `docs/decisions-engine-path.md`。

### 发布包

Release v1.0.2 含 **3 个附件**（覆盖全部四引擎开箱运行）：

- `OCR_qf-v1.0.2-win64.zip`（39MB，扁平布局）：6 产物（`OCR_qf.exe` / `ocr_qf_cli.exe` / `ocr_qf_http.exe` / `ocr_qf_api.dll` + `ocr_qf_api.lib` / `ocr_qf_bench.exe`）+ onnx 运行时 dll（`onnxruntime.dll` / `onnxruntime_providers_shared.dll`）+ `opencv_world455.dll` + VC 运行时（`vcruntime140.dll` / `msvcp140.dll`）+ onnx 默认模型（`assets/models/PP-OCRv6_tiny/`）+ 字体与图标（`assets/icon.png` / 2 个字体，GUI 字体与托盘图标依赖）+ `config.ini` + `QuickStart.md` + `CHANGELOG.md` + `README.md` + `LICENSE`。覆盖 **onnx** 与 **ai** 引擎开箱运行（ai 依赖外部 LLM 服务）。
- `OCR_qf-v1.0.2-paddle-runtime-win64.zip`（132MB）：`engines/paddle/`（`PaddleOCR-json.exe` + dll + 10 语言模型权重）。覆盖 **paddle** 引擎开箱运行。
- `OCR_qf-v1.0.2-tiny-runtime-win64.zip`（255MB）：`runtime/python`（CPU PaddlePaddle 轻量运行时）+ `engines/tiny_worker`（worker.py）。覆盖 **tiny** 引擎开箱运行（config.ini 默认引擎）。

> 部署：主 zip 解压到运行目录后，按需解压对应引擎的运行时 zip 到同一目录（`engines/`、`runtime/` 子目录）。三附件均为 git 忽略的运行时大文件（仓库瘦身时移除，随 Release 发布，不入仓库）。

---

## [v1.0.1] - 2026-12-06

修复 GUI 版 onnx 引擎缺失，并新增四形态统一使用指南。

### 修复

- **GUI（`app/main.cpp`）补齐 onnx 引擎**：核心层与 CLI/HTTP/DLL 门面早已支持 onnx，但 GUI 入口有 5 处遗漏，现已全部修复：
  1. `kEngineNames[]` 补 `"onnx"`
  2. `loadConfig` 补 onnx 模型目录默认值与 `onnx_model_dir`/`onnx_runtime` 的 `resolvePath` 解析
  3. `doWork` 的 modelPath 选择改 `switch`，onnx 取 `cfg.onnx_model_dir`（此前误映射到 paddle 模型目录）
  4. UI 引擎分段控件补 `"onnx"`
  5. 设置页「引擎路径」卡片补 onnx 模型目录 / onnxruntime.dll 两个输入框

- **MyMemory 翻译失败修复（`engines/translate/translators.cpp`）**：此前 MyMemory 翻译报 `状态异常: -1`，无法给出真实原因，两处置于：
  1. `jsonGetNumber` 只解析无引号数字，但 MyMemory 异常时返回 `"responseStatus":"403"`（引号包裹），解析失败误报为 `-1`。现已兼容引号包裹的数字。
  2. 源语言为 `auto`/空时拼出 `langpair=|zh-CN`，被 MyMemory 判为 403 INVALID LANGUAGE PAIR。现改用 MyMemory 的 `auto` 令牌做源语言自动检测。
  - 同时对 429（免费额度每日限流）/403（语言对无效）给出明确错误提示，并建议改用其他翻译后端。

### 新增

- **`docs/USAGE_GUIDE.md`**：四形态统一使用指南（GUI/CLI/HTTP/DLL 同等专业深度），覆盖架构总览、四引擎对比、各形态设计思路/优缺点/代码示例（Python/curl/C#/C++）、统一错误码、构建部署与性能对比。
- `README.md` 文档索引补 `docs/USAGE_GUIDE.md` 条目。

### UI 重设计

减少无关选项：引擎/路径只列「运行时真正已安装」的，未下载的 paddle/tiny 不再显示。

- **识别页「识别配置」**：引擎选择由固定四选分段（`tiny/paddle/ai/onnx`）改为按可用性动态显示——单引擎时显示徽章（`当前引擎：onnx`），多引擎时仅列已安装引擎的分段（主 zip → 只剩 `onnx` 一个）。
- **设置页「AI 识别」卡**：仅当已配置 AI API URL 时显示整卡（主 zip 未配置 → 隐藏）。
- **设置页「引擎路径」卡**：只列已安装引擎的路径项（主 zip → 只剩 onnx 模型目录 + onnxruntime.dll 两个输入框，不再铺开 7 个）。
- **设置页「翻译参数」卡**：只列「当前翻译后端」相关字段（mymemory → 仅邮箱；onlineapi → URL+Key；localhttp → URL+模型名；llamacpp → exe+模型）。
- 新增 `engineAvailable()` 引擎可用性检测（按运行时文件存在性判断），驱动上述条件构建。

### UI 微调（识别结果按钮）

- **识别结果卡片「复制翻译」/「复制OCR内容」按钮**：由上下堆叠（垂直）改为水平并排（`row`），节省垂直空间，两个按钮各占约半宽（`(inW-8)/2`）。

> 注：v1.0.1 tag 之后、v1.0.2 之前还落地的改动（悬停 ⓘ 提示、系统托盘、单实例）已归入上方 [v1.0.2] 小节。

---

## [v1.0.0] - 2026-12-06

首个公开发布版本。四引擎 OCR（tiny / paddle / ai / onnx）全部可用，文档齐备，五种可构建目标全部通过构建与端到端验证。

### 新增

- **Onnx 引擎**：纯 C++ ONNX Runtime（C API 动态加载，无 Python 子进程），det+rec 管线（DB 后处理 + quad 透视变换 + CTC argmax），冷启动 ~308ms，比 tiny/paddle 快约 20×；支持 GPU 可选与 CPU 回退。
- **ocr_qf_bench** 基准工具：对 tiny / paddle / ai / onnx 四引擎做 start / recognize / stop 三段计时对比。
- **统一入口 `OCR_qf.exe`**：收拢共用逻辑到 session 门面，新增外部入口设置页（CLI/HTTP/DLL 开关与状态检测），HTTP 服务端口/绑定地址可配置以避免冲突。
- **外部集成文档**：`docs/CLI_USAGE.md`、`docs/HTTP_API_USAGE.md`、`docs/DLL_USAGE.md`、`docs/INTEGRATION_GUIDE.md`，覆盖三种集成形态与部署说明。
- **`engines/onnx/README.md`**：Onnx 引擎设计定位、依赖、管线超参、配置、性能、构建部署与验证说明。

### 变更

- 文档全面同步四引擎与 bench 目标（README / config.ini / docs 各篇）。
- **仓库瘦身**：修正 `.gitignore` 的 `runtime/` 规则（原规则误忽略 `engines/onnx/runtime/`）；移除 paddle 历史大文件（6 个运行时 dll + 20 个模型权重，共 ~240MB）；`.git` 从 140MB 降至 16MB。
- **构建修复**：`OCR_qf` GUI 目标加 `/MD`，解决 EUI-NEO 静态库（`/MD`）与项目默认 `/MT` 的 RuntimeLibrary 不匹配（LNK2038）。
- 新增 `.gitattributes`（二进制文件标记，避免 CRLF 污染 diff）、`LICENSE`（MIT）、`CHANGELOG.md`。

### 性能

| 引擎 | 启动 | 识别 | 关闭 | 总计 |
|---|---|---|---|---|
| onnx | ~83 ms | ~213 ms | ~12 ms | ~308 ms |
| tiny | ~2906 ms | ~252 ms | ~3000 ms | ~6158 ms |
| paddle | ~653 ms | ~148 ms | ~5000 ms | ~5801 ms |
| ai | 0 ms | ~4014 ms | 0 ms | ~4014 ms（依赖外部 LLM） |

> onnx 无子进程，start/stop 仅加载/释放 ORT session；tiny/paddle 的耗时主要来自子进程（Python worker / PaddleOCR-json.exe）的进程创建与回收开销。

### 已知限制

- EUI-NEO 键盘仅 `onTextInput`（无 onKeyDown/Up）；`PointerEvent` 不含中键与 Shift/Ctrl/Alt 修饰键；`onDrag` 仅响应左键。
- 构建环境：`cmake --build` 在 VS Insiders 2026 下触发 MSBuild Access violation，需改用 VS IDE 构建（详见 README）。
- ai 引擎依赖外部 LLM 服务（OpenAI 兼容 / Doubao / Kimi / Zhipu / Ollama），未启动时识别超时。

---

## 未发布（开发中）

### 已完成但未随 v1.0.0 发布的配套

- `engines/onnx/runtime/opencv_world455.lib`（构建链接依赖）入库，运行时 dll 走下载脚本/Release 附件。
- onnx 默认模型（`assets/models/PP-OCRv6_tiny/`）入库，保证源码开箱即用。
