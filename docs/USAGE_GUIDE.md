# OCR_qf 完整使用指南（四种形态）

> 本文档是 OCR_qf 的**主使用文档**（单一权威来源），完整覆盖 **GUI / CLI / HTTP / DLL** 四种部署形态：每种形态的设计思路、优缺点、调用方式、代码示例，以及统一的错误码 / 结果 JSON / 配置 / 构建 / 部署 / 性能对比。
>
> 深入阅读：[`ARCHITECTURE.md`](ARCHITECTURE.md)（内部架构 / 关键常量）、[`TESTING.md`](TESTING.md)（测试）、[`engines/onnx/README.md`](../engines/onnx/README.md)（onnx 引擎 det/rec 管线细节）。

---

## 1. 架构总览

OCR_qf 是一个基于 C++17 的 OCR + 翻译工具，核心思想是 **"一套核心逻辑，四种部署形态"**——OCR 识别与翻译的实现全部收拢在 `core/` + `engines/`（无 UI 依赖的纯 C++），四种形态只是不同的"外壳"：

```
                    ┌─────────────────────────────────────────────┐
                    │            core / engines（共享核心）          │
                    │  ocr_engine.cpp（引擎调度）                    │
                    │  translator.cpp（翻译后端调度）                 │
                    │  session.cpp（门面：配置/OCR/翻译/JSON/常驻）    │
                    │  engines/{ai,onnx}（注册表模式）              │
                    │  engines/translate/（4 个翻译后端）            │
                    └─────────────────────────────────────────────┘
                              │ 复用
     ┌────────────────────────┼────────────────────────────┐
     ▼                        ▼                   ▼              ▼
   GUI (OCR_qf.exe)      CLI (ocr_qf_cli.exe)  HTTP (ocr_qf_http.exe)  DLL (ocr_qf_api.dll)
   EUI-NEO 图形界面       一次性进程           常驻 RESTful 服务         纯 C ABI 库（宿主内嵌）
```

**分层设计**（细节与关键常量见 [`ARCHITECTURE.md`](ARCHITECTURE.md)）：

| 层 | 内容 | 说明 |
|---|---|---|
| **数据/配置层** | `config/app_config.{hpp,cpp}` | `AppConfig`（引擎/后端/路径/UI/外部开关），`loadConfig`/`saveConfig` 读写 `config.ini`（key=value）；`validateConfig()` 集中钳制全部数值范围（load/save 两侧共用，config.ini 永远合法） |
| **门面层** | `core/session.{hpp,cpp}` | `loadRuntimeConfig`（按 baseDir 解析相对路径）、`runOcr`/`runTranslate`、JSON 序列化、`OcrSession`（引擎常驻 + `std::mutex` 互斥） |
| **引擎层** | `core/ocr_engine.cpp`、`core/translator.cpp` | `createOcrEngine(cfg)` 经**注册表**（名字 → 工厂）分发；2026-12-09 起 tiny/paddle 移除，新引擎注册即可接入，无需改 core 层；翻译后端同理 |
| **引擎实现** | `engines/{ai,onnx}` | 各自实现 `IOcrEngine`（`start`/`recognize`/`stop`/`name`），经 `registerOcrEngine` 登记 |
| **外壳层** | `app/`（GUI）、`cli/`、`http/`、`dll/` | 四种形态各自的入口，复用核心层 |

### 1.1 双引擎

| 引擎 | 实现方式 | 模型 | 冷启动（start） | OCR 识别 | 依赖 |
|---|---|---|---|---|---|
| `ai` | 大模型（OpenAI 兼容 vision 接口；OpenAI / Doubao / Kimi / Zhipu / Ollama 等均用同一格式，只需配 URL + Key + 模型名） | 远端 LLM | 视网络 | 视网络 | 远端 API（`ai.*`） |
| `onnx` | **原生 C++ ONNX Runtime**（ORT C API 动态加载，无 Python 子进程） | `assets/models/PP-OCRv6_tiny`（`det/rec.onnx`） | **~0.3s** | ~150–250ms | `engines/onnx/runtime/onnxruntime.dll` + `opencv_world455.dll` |

> **历史**：tiny（Python 子进程）/ paddle（外部 exe）两条路线已于 2026-12-09 移除；引擎层改为注册表模式（`registerOcrEngine`），接入新引擎不再需要改动 core 层。
>
> **onnx 引擎定位**：完全用 C++ 在进程内推理，不依赖 Python 子进程，冷启动约 0.3s。onnx 在 `onnxruntime_providers_cuda.dll` 存在时自动启用 CUDA 执行器，缺失时回退 CPU。
>
> **分段基准**：`ocr_qf_bench.exe`（`bench/bench_main.cpp`）直接调用引擎 `start / recognize / stop` 三段分别计时（CLI/HTTP/DLL 的门面每次进程都重载模型，无法分段），`--image <png> --runs N` 可指定图片与次数。

### 1.2 四翻译后端

| 后端 | 说明 | 依赖 |
|---|---|---|
| `mymemory` | MyMemory 免费翻译（免 API Key，默认） | 外网 |
| `onlineapi` | 通用在线翻译 API | 外网 + API Key |
| `localhttp` | 本地 HTTP 翻译服务 | 本地服务 |
| `llamacpp` | 本地大模型（llama.cpp） | 本地 exe + 模型 |

---

## 2. 四种形态总览对比

| 对比项 | GUI | CLI | HTTP | DLL |
|---|---|---|---|---|
| **部署形态** | 独立 GUI 进程（EUI-NEO） | 独立 exe（一次性） | 独立服务进程（常驻） | 宿主进程内链接/加载 |
| **子系统** | WINDOWS（无 stdout） | CONSOLE（有 stdout） | CONSOLE（有 stdout） | 库（无独立进程） |
| **调用方式** | 双击 / `OCR_qf.exe` | `subprocess` / `CreateProcess` | HTTP 请求（curl/fetch/requests） | 函数调用（C ABI / ctypes / P/Invoke） |
| **引擎生命周期** | 常驻（GUI 会话内复用） | 每次调用重新 start/stop | 服务常驻，跨请求复用（热缓存） | 宿主进程内常驻（init→shutdown 之间） |
| **并发** | 单线程 UI | 无（每次独立进程） | 每连接一个线程，OCR 互斥串行 | 宿主内多线程，OCR 互斥串行 |
| **跨语言** | 仅图形交互 | 仅子进程方式 | 任意语言（HTTP） | 任意语言（C ABI） |
| **崩溃隔离** | 独立进程 | 与 GUI 独立 | 与 GUI 独立 | DLL 异常可能波及宿主（互斥 + 错误码防护） |
| **首调开销** | 首次 OCR 2–10s，之后复用 | 每次 2–10s | 仅首次请求 2–10s | 仅首次 OCR 2–10s（热调用实测 0.06s） |
| **部署依赖** | exe + 运行时 | exe + 运行时 | exe + 运行时 | dll + `vcruntime140.dll` + `msvcp140.dll` + 运行时 |

**选型建议**：交互使用 → GUI；脚本 / CI / 一次性任务 → CLI；跨机器 / 浏览器 / 多客户端 → HTTP；宿主应用内嵌集成 → DLL。

---

## 3. GUI 形态（`OCR_qf.exe`）

### 3.1 设计思路

`OCR_qf.exe` 是**唯一需要记住的入口**，基于 **EUI-NEO**（C++17 声明式 UI 框架）构建。它本身是 WINDOWS 子系统（EUI-NEO 要求），按第一个参数分发：无参数 / `--gui` 启动图形界面；`--cli` / `--http` 用 `CreateProcessW` 转发给独立 console exe（`app/launcher.cpp`）。

**为什么转发而不合并**：GUI 是 WINDOWS 子系统、无 stdout；CLI/HTTP 是 CONSOLE 子系统、依赖 stdout。合成一个 exe 只能二选一子系统。转发保留了各自的子系统隔离与 stdout 行为。launcher 通过 `STARTF_USESTDHANDLES` 把父进程传入的标准句柄交给 console 子进程，保证管道 / `>` 重定向下的 stdout 不丢失（**不用** `AttachConsole`——它会把 stdout 重置为 `CONOUT$` 破坏重定向）。双击启动时句柄无效，Windows 自动为 console 子进程开窗口。

```
OCR_qf.exe（WINDOWS 子系统，EUI-NEO）
  ├─ 无参数 / --gui   → eui_app_run()（GUI）
  ├─ --cli <参数>     → CreateProcessW → ocr_qf_cli.exe（透传 stdout/退出码）
  ├─ --http <参数>    → CreateProcessW → ocr_qf_http.exe（透传 stdout/退出码）
  └─ --help           → MessageBox 显示用法
```

### 3.2 界面布局

侧边栏 + 卡片化工作台：

| 区域 | 内容 |
|---|---|
| **识别配置卡** | 引擎分段选择器（仅列出已安装引擎：`ai` / `onnx`）、翻译后端选择器（`mymemory`/`onlineapi`/`localhttp`/`llamacpp`）、源/目标语言输入（**一行两列**，2026-12-10 方案 A）、**AI 快捷配置折叠区**（2026-12-10 新增：服务商分段六家 Ollama/OpenAI/DeepSeek/Kimi/Zhipu/自定义，选中回填 URL+模型名；URL/Key/模型名与设置页 AI 卡互通；Key 密码回显） |
| **执行卡** | 三个输入源按钮（**一行三列**）：截图 / 粘贴图片 / 粘贴文本（2026-12-10 方案 A 语义化改名，消除两个「粘贴」歧义）。截图框选覆盖窗的选区外按 `kDim = 150`（≈0.59 亮度）暗化，取景时仍能看清屏幕内容 |
| **结果卡** | 顶部四按钮「复制OCR内容 / 复制翻译 / **编辑** / **清空**」（2026-12-10 图文对照版：有修正时「复制OCR内容」自动变「复制修正版」；**按钮宽度按文案自适应**——窄栏按文案估算宽完整显示、宽栏等宽均分，文字不再截断；清空：原文、译文、识别块、分段、可信度、警示标志、性能磁贴与图文联动/编辑状态一并归零，**原图预览保留**——清空只抹结果，用户可对照图片重新识别；状态栏提示「已清空识别结果」；详细指标与预览区的折叠状态不重置）；**图文对照双栏（2026-12-10 新增）**：宽屏左栏原图预览（40% 宽，`ui.image` 文件源 + `fit=Contain`）+ 右栏结果（60% 宽），窄屏自动回退为上下堆叠；**左栏带独立面板底板**（比卡片表面略亮 + 勾边圆角），与右侧文本区明确分开，**底板高度随内容收缩并与右栏等高**（2026-12-10 方案 A）；**原图保存**：doWork 识别前把输入图 imencode 成 PNG 存临时目录（序号文件名 `ocr_qf_last_shot_<tick>.png`，写前删旧原图、恒留一张——2026-12-13 修复第二次截图预览停留第一张），渲染层据此显示；**bbox 叠加**：问题块黄框、AI 复核块蓝框、选中块加粗，正常块默认不画框，**框只描边不填充**（框内图像完整可见）；点框/点原文段双向联动高亮（`selectedBlockIdx`）；**缩放**：预览区下方「− / + / 适应 / 复位」按钮 + 尺寸提示（范围 0.5~4.0，会话级不持久化），**图片与选框同步缩放**（2026-12-10 修复：图片显式定位到 bbox 显示矩形 + `fit=Stretch`），放大超出容器部分按框裁剪；识别文本（按阅读顺序排序 + 段落聚合拼接）+ 译文，整段复制走顶部按钮，原文与译文各带独立「折叠 / 展开」按钮；**轻量编辑（2026-12-10 新增）**：「编辑」按钮切换原文区为可编辑 multiline 输入框（`editedText` 独立缓冲），有修正时复制走修正版——机读文本与人工修正分开存储，不静默覆盖；识别块（bbox + 置信度）、**性能指标卡**（2026-12-10 重构为 L1/L2/L3 三层：**L1 主层**默认显示 5 磁贴——总耗时 / 主识别耗时（**主引擎为 AI 时标签自动变「AI 识别」**）/ AI 复核（onnx 引擎下复核实际执行时出现，标签带「候选/替换」块数）/ 翻译（未启用时隐藏）/ 可信度；**L2 引擎层**折叠区——引擎启动 / 二次识别 / 引擎关闭 / 内存峰值，**有值才显示**；**L3 AI 明细层**折叠区——候选/裁块/替换/变更块数、裁块/HTTP/解析三段耗时、裁块图片字节量，仅复核触发时显示；折叠状态存 `collapseMetrics` 默认折叠）、自动复制开关、识别成功提示弹窗（toast，字号可调）；**低置信度/疑似 l/1 混淆时顶部黄色警示横幅（通栏、横跨两栏），原文仅对问题块按段渲染警示黄** |
| **设置页** | 「界面」卡（**界面主题**（`ui.theme`：蓝/绿/紫/橙/红/深色 6 套配色，切换即时生效，「复制成功」提示弹窗配色随主题适配；全局默认字体为微软雅黑）/ 字号 / 关闭时最小化到托盘）、「识别后行为」卡（**识别后自动复制**（默认开）、**复制成功提示弹窗开关**（`ui.toast_enabled`）/ 弹窗持续时长 / 弹窗两行字号）、「AI 识别」卡（**常显**；OpenAI 兼容 vision 接口的 URL / Key / 模型名三项——原「服务商」5 段选择已于 2026-12-10 删除，5 家服务商全走同一格式，无需区分；**低置信块 AI 复核开关 + 触发阈值 + 块数上限**（2026-12-10 新增，默认关，见下方交互流程第 3 条；开关开但 AI 地址未配置时就地黄字提醒「复核不会生效」）、「引擎路径」卡（onnx 模型目录 / onnxruntime.dll 路径 / **大图分块检测开关与块大小**（默认开，384px）、**低置信度二次识别开关与阈值**（默认开）、**低置信块增强预处理开关**（默认开）、**推理线程数与扩展图优化**（默认开）、**内存 arena 上限 MB**（默认 2048，0=关闭上界，2026-12-10 新增））、「翻译参数」卡（**执行翻译**默认关；按所选后端只列相关项——OnlineApi 后端含 URL / Key / **翻译模型名**（2026-12-10 新增，此前借用 AI 卡的视觉模型名））；仅列已安装引擎与当前后端相关项；数值输入非法/越界自动钳制（与 CLI 读配置同一套规则，见 §5.1）；末尾「应用」卡提供**重启**与**退出**两个按钮（2026-12-10 新增退出）：重启 = 保存配置 + 关引擎 + 启新实例 + 退本进程（让会话级设置生效）；退出 = 保存配置 + 关引擎 + 释放互斥体 + 退本进程（不启新实例） |
| **外部入口页** | 开关 CLI / HTTP / DLL 三种外部形态（自动检测产物是否就绪、HTTP 服务是否运行），修改 HTTP 端口 / 绑定地址 / **交互式截图开关与超时**（`external.http.interactive_capture` / `external.http.capture_timeout_sec`，2026-12-09 新增）；HTTP 卡片提供**「启动服务 / 停止服务」按钮**（2026-12-09 新增）直接拉起或关闭 `ocr_qf_http.exe` 进程——启动前做端口预检（占用即提示不盲启），服务以**独立进程**运行（GUI 关闭后继续存活，需手动停止），启停结果在状态行提示（错误用警示色）；**「服务跟随 UI 同开同关」开关**（2026-12-10 新增，`external.http.follow_ui`）开启后服务随 GUI 启动自动拉起、随 GUI 关闭自动停止；**「显示 HTTP 服务控制台窗口」开关**（`external.http.no_window`，默认隐藏） |

### 3.3 交互流程

1. **选择输入源**：截图（框选覆盖窗 → 捕获，支持取消；选区外按 `kDim = 150` 暗化，兼顾「突出选区」与「看清取景」；最终图像在选区结束瞬间抓取（实时像素），覆盖层预览是会话开始时的冻结快照——选区期间屏幕变化则两者略有差异（2026-12-15 起选区直抓））、粘贴图片（`CF_BITMAP`/`CF_DIB`）、粘贴文本（`CF_UNICODETEXT`）。识别页也可用「AI 快捷配置」区预先填好 AI URL/Key/模型名（选服务商自动回填，与设置页 AI 卡互通）。
2. **引擎常驻复用**：`doWork` 中比较「引擎类型 + 模型路径 + Python 解释器」，一致则复用常驻引擎（`g_engine`），仅配置变化时重建。第二次起引擎启动 ≈ 0ms。
3. **识别**：`g_engine->recognize(img)` 返回 `OcrResult`（`blocks` + `fullText()`）。blocks 先经 `sortInReadingOrder()` 按阅读顺序重排（行聚类 → 行内按 x → 行按 y），`fullText()` 再按段落聚合拼接（同行直拼、跨行换行）。onnx 引擎开启「低置信度二次识别」（`rec.refine`）时，置信度低于阈值的块会放大后重识别一次，更可信才替换；开启「低置信块增强预处理」（`rec.enhance`）时，二次识别的 crop 先做灰度化 + CLAHE 增强；开启「低置信块 AI 复核」（`ai.refine_enabled`，2026-12-10 新增，默认关）时，二次识别后仍低于 `ai.refine_threshold` 的块裁成小图（外扩 4px 边距）一次性交给 AI 视觉模型重读（`AIEngine::recognizeRegions`，一次请求带全部图片、按编号逐张输出），结果替换原块文本并标记 `reviewedByAI`（AI 无置信度，复核块 confidence 置 0），状态栏与结果卡横幅提示复核块数（见 §5.1 配置表）。**复核未生效的三种场景均有提示**（2026-12-10 提示补全）：① 开关开但 `ai.api_url` 未配置 → 状态栏「AI 复核已开启但未配置 AI 地址，已跳过」，设置页就地黄字提醒；② 复核请求失败（网络/超时/无 content）→ 状态栏「AI 复核失败: <原因>」（此前该提示被状态行重新赋值覆盖，属修复）；③ 无低置信块 → 静默（无需提示，复核未触发是正常状态）。
4. **翻译**（`enable_translate` 开启时）：`createTranslator(cfg)` 逐次 start/stop，得到译文。
5. **自动复制**（`auto_copy` 开启）：翻译有效则复制译文，否则复制原文；`toast_enabled` 开启且 `toast_duration_sec > 0` 且为 OCR 源时弹提示窗（`toast_enabled` 关闭则不再弹出，见设置页「识别后行为」卡）。
6. **低置信度/ l/1 审核提示**：平均可信度 < 0.75（`kLowConfidenceThreshold`）或任一块疑似 l/1 混淆（`looksLikeOneForEll`）时，结果卡顶部显示黄色警示横幅；原文渲染走 `buildSegmented()` 分段，仅对问题块（单块 confidence < 0.75 或 l/1 嫌疑）着警示黄，其余段保持正常色。若本次有块经 AI 复核替换（`ai.refine_enabled` 开启且存在低置信块），结果卡额外显示蓝色「AI 复核 N 块」横幅（复核块 confidence=0 本就触发标黄，横幅语义是「已处理、请核对」而非「可疑」）。**两条横幅高度随字号自适应**：按文案行数 × 行高 + 上下内边距推算（`bannerHeightFor`），并把文字限宽在色块内换行——`ui.font_size` 调到大字号（设置页上限 40px）时横幅不会把文字挤出框外。**横幅位置为卡片顶部通栏**（横跨双栏，2026-12-10 方案 A：此前塞在右栏内部会把按钮/原文整体下移、与左栏不对称）。
7. **结果文本复制**：整段复制走结果卡顶部「复制OCR内容 / 复制翻译」按钮（复制的是完整原文 / 译文）。**有修正时**（进入编辑模式并改过文本）「复制OCR内容」自动变「**复制修正版**」，复制的是 `editedText`（用户修正版），状态栏提示「修正版已复制到剪贴板」。
8. **清空结果**：点「清空」按钮，加锁清除 `originalText` / `translatedText` / `blocks` / `segs` / 可信度与警示标志 / 各耗时字段（含 AI 复核耗时、候选块数、二次识别耗时、内存峰值与 AI 复核明细）/ AI 复核块数 / 图文联动与编辑状态（`selectedBlockIdx` / `editMode` / `editedText` / `hasEdits`），并把原文/译文两个折叠状态复位为展开；**详细指标折叠区与预览区的展开状态不重置**（折叠是用户阅读偏好，与结果内容无关）；**原图预览保留**（`shotPath` 不清空——清空只抹结果，用户可对照图片重新识别）。性能磁贴显示 `—`，AI 复核磁贴与 L3 明细随 `aiRefineMs` 归零而隐藏。清空只是抹掉界面结果，不改动引擎与配置。
9. **原文 / 译文独立折叠**：两个区块的标签行右侧各有「折叠 / 展开」按钮（`btn_fold_orig` / `btn_fold_trans`），状态存 `AppState::collapseOrig` / `collapseTrans`，互不影响；折叠时只隐藏内容区，标签行保留，便于在长文本间快速跳转。
10. **图文对照与联动（2026-12-10 新增）**：识别完成后结果卡显示原图预览（左栏，宽屏）——预览区带**独立面板底板**（比卡片表面略亮 + 勾边），与右侧文本区明确分开；**底板高度随内容收缩、与右栏等高**（2026-12-10 方案 A：底板 = max(内容高, 右栏高)，扁图时图片容器收到实际显示高，不再留大片空白）；问题块黄框、AI 复核块蓝框（**只描边、不填充**，框内图像完整可见）；点击原文问题段或图上 bbox 都会高亮对应块（`selectedBlockIdx`，再次点击取消）；预览区下方「− / + / 适应 / 复位」按钮缩放图片（0.5~4.0，会话级），**图片与选框同步缩放**（2026-12-10 修复：图片显式定位到 bbox 显示矩形并 `fit=Stretch` 拉伸，此前 `fill + Contain` 导致缩放只动选框、图片不动），放大超出部分按容器裁剪。无图（文本输入 / 取消）时预览区不显示，结果卡回退单栏。**警示/AI 复核横幅提为卡片顶部通栏**（横跨两栏，不再挤在右栏内把内容下移）。
11. **轻量编辑（2026-12-10 新增）**：点「编辑」按钮进入编辑模式——原文区切换为可编辑 multiline 输入框，直接修改文本；改过的文本与识别原文分开存储（`editedText` vs `originalText`），复制时提示「修正版」；点「退出编辑」恢复只读视图（修正保留，不丢失）。机读文本与人工修正分离是 OCR 审查 UX 的通用原则（重新识别不静默覆盖人工修正）。
10. **应用重启 / 退出**：设置页「应用」卡的「重启」「退出」两个按钮，或系统托盘右键菜单「显示 / **重启** / 退出」。重启流程：保存当前配置 → 关闭常驻 OCR 引擎 → 释放单实例互斥体 → 启动新进程 → 退出旧进程（用于让仅重启生效的会话级设置 `rec.intra_threads` / `rec.graph_opt` / `det.tile_size` 重新加载）；退出流程：保存配置 → 关引擎 → 释放互斥体 → 退出本进程（不启新实例）。两者共用忙碌保护（识别进行中拒绝）与「保存配置」步骤。
11. **状态栏**：`就绪 | 引擎:onnx | 后端:mymemory | 源:截图`，完成后追加耗时与复制状态。

### 3.4 线程安全

`doWork`（worker 线程）与 `compose`/`onClick`（主 UI 线程）并发读写 `AppState`，全部通过 `g_stateMtx` 保护：
- **渲染**：`compose` 开头一次性快照易变字段（`RenderState`），后续从局部变量读；
- **写**：`doWork` 把结果累积到局部，`finish()` 里一次性加锁提交；
- **交互**：`onClick`/`onChange` 内对 `cfg`/`status`/文本的写加锁。
- 绝不把锁跨 OCR/翻译等耗时调用持有（避免把 worker 阻塞锁住）。

### 3.5 GUI 代码组织

`app/main.cpp` 原 1900+ 行混杂全部 GUI 逻辑，已按职责拆分到 `app/ui/`（`main.cpp` 仅保留入口 + compose 骨架 + 侧边栏，约 325 行）：`ui_state`（状态/锁/缓存/阈值常量）、`ui_flow`（OCR 主流程/剪贴板/Toast）、`ui_names`（名称表）、`ui_widgets`（卡片/提示/输入框等通用构件）、`ui_recognize_page` / `ui_settings_page` / `ui_external_page`（三个页面）。

页面渲染统一接口 `renderXxxPage(ui, rs, live, style, inW)`：`rs` 为渲染快照（只读），`live` 为真实状态（写回时加锁）；跨线程规则与拆分前完全一致。**文件职责明细见 [`ARCHITECTURE.md`](ARCHITECTURE.md) §3.1**。

### 3.6 优缺点

| 好处 | 说明 |
|---|---|
| **交互友好** | 双击即用，图形界面，支持框选截图、剪贴板、自动复制、toast 提示；结果文本一键复制、一键清空、原文/译文独立折叠 |
| **引擎常驻** | GUI 会话内复用引擎，第二次 OCR 启动 ≈ 0ms |
| **统一入口** | 一个 exe 分发 GUI/CLI/HTTP，用户只需记住 `OCR_qf.exe` |
| **配置可视化** | 侧边栏「外部入口」页可开关外部形态、改 HTTP 端口/地址 |
| **进程隔离** | 与 CLI/HTTP 独立进程，互不影响 |

| 局限 | 说明 |
|---|---|
| **GUI 子系统无 stdout** | 错误提示用 `MessageBox`（双击与命令行都可见）；无法直接管道 |
| **依赖 EUI-NEO** | 构建需 EUI-NEO v0.6.7 二进制 SDK，且 GUI 目标需显式 `/MD`（见 §6） |
| **截图源需交互式覆盖窗** | 交互式框选截图依赖覆盖窗；非 GUI 形态用**无头抓屏**（`--capture-*` / `/capture` / `ocr_qf_capture*`，2026-12-09 新增）替代——调用即返回，无需用户操作 |
| **单实例** | 一个 GUI 进程一份引擎实例，多配置场景用 CLI/HTTP |

### 3.7 使用

```bash
# 启动图形界面（双击或命令行）
OCR_qf.exe
OCR_qf.exe --gui

# 通过统一入口调用 CLI / HTTP（透传 stdout / 退出码）
OCR_qf.exe --cli --image test.png --engine onnx --no-translate
OCR_qf.exe --http --port 8080
```

> **外部入口开关**：GUI「外部入口」页可分别开启/关闭 CLI / HTTP / DLL。开关写入 `config.ini`（`external.cli.enabled` 等），统一入口分发前检查开关，DLL 的 `ocr_qf_init` 也会检查。关闭后对应形态不可用（弹窗提示并返回 2）。

---

## 4. CLI 形态（`ocr_qf_cli.exe`）

### 4.1 设计思路

独立于 GUI 的一次性命令行工具，只链接 `core + engines`（不加载 EUI-NEO / GLFW / OpenGL）。真正干活的代码（OCR、翻译）是无 UI 依赖的纯 C++，单独编译成 exe 即可脱离 EUI-NEO 独立运行，被脚本 / CI / 其他程序调用。

### 4.2 优缺点

| 好处 | 说明 |
|---|---|
| **进程隔离** | CLI 崩溃不拖垮 GUI，生命周期完全独立 |
| **轻量** | 可执行文件约 182 KB，启动快、占用小 |
| **易被调用** | 标准 `CreateProcess` / `system()` / Python `subprocess` 即可；输出单行 JSON，天然适配管道（`| jq`、`json.loads`） |
| **无显示器依赖** | 接受文件 / 剪贴板 / 文本输入，也可用**无头抓屏**（`--capture-full` / `--capture-window` / `--capture-rect`，2026-12-09 新增）直接截屏识别，不需要 GUI 的交互式覆盖窗 |
| **退出码规范** | 0/2/4/5/6/7 精确表达失败原因 |
| **配置独立** | `--config` 可指向任意配置文件，不影响 GUI |

| 坏处 | 说明 |
|---|---|
| **引擎重复加载** | 每次调用重新 `start()`（onnx ~0.3s） |
| **无常驻** | 一次性进程，用完即 `stop()`，无引擎热缓存 |
| **无并发** | 每次独立进程，无法共享引擎状态；高并发需多实例 |
| **部署体积** | 需与 GUI/HTTP 共享同一份运行时依赖 |

### 4.3 用法

```bash
ocr_qf_cli.exe [输入] [选项]
```

**输入来源（五选一，必须提供其一）**

| 参数 | 说明 |
|---|---|
| `--image <file>` | PNG/BMP 图片文件（走 OCR） |
| `--clipboard-image` | 系统剪贴板中的图片（走 OCR） |
| `--text <string>` | 直接传入待翻译文本（跳过 OCR） |
| `--clipboard-text` | 系统剪贴板中的文字（跳过 OCR） |
| `--capture-full` | **服务器抓屏**：截取整个主屏后识别（2026-12-09 新增，无头抓屏） |
| `--capture-window <标题>` | **服务器抓屏**：截取标题匹配的窗口后识别（子串匹配、大小写不敏感，取最顶层可见窗口；跳过不可见/工具窗/自身进程窗口） |
| `--capture-rect X,Y,W,H` | **服务器抓屏**：截取指定屏幕矩形后识别（四个逗号分隔整数，越界自动钳制到屏幕内） |

> **抓屏参数说明**：三个 `--capture-*` 参数互斥（与 `--image` 等冲突时报退出码 `2`）；抓到的画面直接进 OCR，无需先落盘。抓屏失败退出码 `8`（详见 §4.4）。`--capture-rect` 的格式解析是**严格模式**：`12abc` 这类非纯数字会被拒绝（不像 `atoi` 那样静默截断）。

**选项**

| 参数 | 说明 | 默认 |
|---|---|---|
| `--engine <ai\|onnx>` | OCR 引擎（`onnx` = 原生 C++ ONNX Runtime，无 Python 子进程） | 读 `config.ini` |
| `--backend <mymemory\|onlineapi\|localhttp\|llamacpp>` | 翻译后端 | 读 `config.ini` |
| `--source-lang <code>` | 源语言（`auto` / `en` / `zh-CN`） | 读 `config.ini` |
| `--target-lang <code>` | 目标语言（`zh-CN` / `en`） | 读 `config.ini` |
| `--no-translate` | 只做识别/原文，跳过翻译 | 否 |
| `--config <path>` | 指定配置文件 | `exe 目录/config.ini` |
| `--help` / `-h` | 显示帮助 | — |
| `--version` / `-v` | 显示版本 JSON | — |

**示例**

```bash
# 识别图片（onnx，原生 C++ ONNX Runtime，无 Python 子进程）
./build/ocr_qf_cli.exe --image shot.png --engine onnx --no-translate
# 剪贴板图片 → 翻译成英文
./build/ocr_qf_cli.exe --clipboard-image --backend mymemory --target-lang en
# 纯文本翻译
./build/ocr_qf_cli.exe --text "你好世界" --backend mymemory --target-lang zh-CN
# 指定自定义配置文件
./build/ocr_qf_cli.exe --image shot.png --config D:/cfg.ini
# 服务器抓屏（整屏 → 识别，2026-12-09 新增）
./build/ocr_qf_cli.exe --capture-full --engine onnx --no-translate
# 截取指定窗口后识别（标题子串匹配）
./build/ocr_qf_cli.exe --capture-window 记事本 --engine onnx --no-translate
# 截取指定屏幕矩形后识别
./build/ocr_qf_cli.exe --capture-rect 0,0,800,600 --engine onnx --no-translate
```

> **注意**：`ocr_qf_cli.exe` 双击打开会闪退——这是**正常状态**：无参数时打印帮助并以 exit 2 退出，控制台窗口一闪而过。它只应在命令行 / 脚本中被调用。

### 4.4 输出与退出码

**stdout 仅一行 JSON**（引擎初始化日志走 stderr），可直接 `| jq` 或 `json.loads` 解析。字段见 §5.3。

| 退出码 | 含义 |
|---|---|
| `0` | 成功 |
| `1` | 未分类错误（异常） |
| `2` | 参数/用法错误（缺参数、未知参数、输入来源冲突、`--capture-rect` 格式非法） |
| `4` | OCR 引擎启动失败 |
| `5` | OCR 识别失败 |
| `6` | 翻译失败（识别成功但翻译失败；仍输出识别结果） |
| `7` | 输入读取失败（文件不存在 / 剪贴板为空） |
| `8` | 抓屏失败（`--capture-*` 现场抓屏失败：抓屏 API 失败 / 窗口未找到 / 矩形越界钳制后为空；与 `7` 的区分——`7` 是「你给我的输入我读不到」，`8` 是「你要我现场抓，我抓不到」） |

### 4.5 Python 调用

```python
import subprocess, json

r = subprocess.run(
    ["./build/ocr_qf_cli.exe", "--image", "shot.png", "--engine", "onnx", "--no-translate"],
    capture_output=True,
)
if r.returncode == 0:
    data = json.loads(r.stdout.decode("utf-8"))
    print(data["original_text"])
elif r.returncode == 6:
    data = json.loads(r.stdout.decode("utf-8"))
    print("识别成功但翻译失败:", data["translation_error"])
else:
    print("失败，退出码", r.returncode, r.stdout.decode("utf-8"))
```

---

## 5. 统一约定（四形态共用）

### 5.1 配置

- 四者默认都读 **自身所在目录**（exe 目录 / DLL 目录）的 `config.ini`；CLI/HTTP 可用 `--config` 覆盖，DLL 在 `ocr_qf_init` 时传入路径，GUI 读 exe 目录。
- **config.ini 不入库**：含 `translate.online_api_key` / `ai.api_key` 等敏感字段，仓库只保留 `config.example.ini` 模板（`.gitignore` 已忽略 `/config.ini`）；首次运行程序会按默认值生成，或从模板复制后修改。
- 相对路径（引擎、模型、onnx）一律按自身目录解析（`resolvePath(baseDir, value)`），从任意工作目录启动都能找到依赖。
- **onnx 路径**：`paths.onnx_model_dir`（含 `det/det.onnx` + `rec/rec.onnx`）与 `paths.onnx_runtime`（`onnxruntime.dll` 路径，空时按 `runtime/onnxruntime.dll`、`engines/onnx/runtime/onnxruntime.dll`、`onnxruntime.dll` 自动探测）。
- 配置均不热更新：CLI 一次性进程无此问题；HTTP 改配置需重启；DLL 需 `shutdown` + `init` 重载。**唯一例外是 GUI**：设置页改动走「写内存态 + 落盘」双通道，当次会话立即生效（`rec.refine` / `rec.enhance` 等引擎内开关在下次识别时即用新值，无需重启）。手改 `config.ini` 文件对已运行的 GUI 同样不生效，需重启。
- **外部入口**（GUI「外部入口」页管理）：`external.cli.enabled` / `external.dll.enabled` / `external.http.enabled`（默认 `1`）；`external.http.port`（默认 `8080`，**须为 1~65535 的纯数字**，非法值回落 8080 并打印告警）/ `external.http.bind`（默认 `127.0.0.1`）/ `external.http.token`（非回环 bind 时必填，见下）；**抓屏开关**（2026-12-09 新增）：`external.http.interactive_capture`（默认 `0`，交互式截图总开关）与 `external.http.capture_timeout_sec`（默认 `60`，合法域 10~300）；**服务跟随开关**（2026-12-10 新增）：`external.http.follow_ui`（默认 `0`，开启后服务随 GUI 同开同关）与 `external.http.no_window`（默认 `1`，控制台窗口隐藏）。
- **HTTP 认证（fail-closed）**：`bind` 为回环地址（`127.0.0.1`/`localhost`/`::1`）时令牌可选；为非回环地址（`0.0.0.0` 或局域网 IP）时**必须**配置令牌（≥8 字符），否则服务拒绝启动。客户端经 `X-OCR-QF-Token` 请求头或 `?token=` 查询串传递；`/health` 与 `OPTIONS` 预检豁免。并发连接上限 16，超限回 `503`。
- **令牌传参优先级**（高 → 低）：`--token-file <p>`（读文件、去首尾空白，**推荐**）> 环境变量 `OCR_QF_HTTP_TOKEN` > `--token <t>`（会出现在进程命令行，仅临时调试）> `external.http.token`。前两种途径不会把令牌暴露给同机能列进程的用户（Windows 下 Process Explorer 等可见完整命令行）。启动日志只打印实际生效的**来源**，不打印令牌本身。完整契约见 [`API_REFERENCE.md`](API_REFERENCE.md) §1.1。

**`config.ini` 全部键**：

| 配置项 | 说明 |
|---|---|
| `engine` | OCR 引擎：`AI` / `Onnx`（2026-12-09 起 Tiny / Paddle 已移除，旧配置残留值静默回落 `Onnx`） |
| ~~`ai.provider`~~ | **2026-12-10 已废弃删除**。原值 `OpenAiCompatible` / `Doubao` / `Kimi` / `Zhipu` / `Ollama`——这 5 家全部提供 OpenAI 兼容接口，`ai_engine.cpp` 构造的就是标准 chat completions 请求体，该键**无任何消费点**（选哪家运行时行为完全一致），厂商差异由 `ai.api_url` / `ai.api_key` / `ai.model` 三件套表达。旧配置残留行被静默忽略，下次保存时自然抹掉 |
| `translate.backend` | 翻译后端：`MyMemory` / `OnlineApi` / `LocalHttp` / `LlamaCpp` |
| `translate.online_api_model` | 翻译「OnlineApi」后端的模型名（**2026-12-10 新增**，设置页「翻译参数」卡选 OnlineApi 后端时出现）。此前该后端借用 `ai.model`（AI OCR 的视觉模型名），但翻译卡没有模型名输入框——拿 `qwen2.5-vl` 之类视觉模型翻译文本会失败/乱码且无处可改。现独立成键，与 `translate.local_http_model` / `translate.llamacpp_model` 对称；**留空则沿用 `ai.model`**（兼容旧配置，行为不变） |
| `translate.enabled` | 是否执行翻译（`1` = 开，`0` = 只识别）。**2026-12-10 起默认 `0`（关）**：翻译走 MyMemory 免费接口（有每日配额且依赖外网），默认关闭避免被动吃网络往返；需要时在设置页勾选 |
| `translate.source_lang` | 源语言（`auto` = 自动检测） |
| `translate.target_lang` | 目标语言（如 `zh-CN`） |
| `ui.auto_copy` | 识别后自动复制结果到剪贴板（`1` = 开）。**2026-12-10 起默认 `1`（开）**：使用姿势是「截一块 → 拿去别处粘贴」，自动复制省掉手动点按钮 |
| `ui.theme` | 界面主题：`Blue` / `Green` / `Purple` / `Orange` / `Red` / `Dark`（设置页「界面」卡可切换，即时生效；旧配置无此键时默认 `Blue`） |
| `ui.toast_enabled` | 识别成功提示弹窗总开关（`1` = 开，默认；`0` = 关闭后不再弹出。仅在 `ui.auto_copy=1` 且为 OCR 源时生效；旧配置无此键时默认开启） |
| `ui.font_size` | 结果文本字号（范围 10~40，超范围自动钳制） |
| `ui.tray_on_close` | 关闭时最小化到系统托盘（`1` = 开；`0` = 点「X」直接退出，下次启动生效） |
| `ui.toast_duration_sec` | 识别成功提示弹窗持续秒数（`0` = 不弹；范围 0~10，超范围自动钳制） |
| `ui.toast_font_size` / `ui.toast_font_size_line1` | 提示弹窗字号（范围 8~48，超范围自动钳制） |
| `det.tile_size` | onnx 大图分块检测块大小（px）：`0` = 关闭（整图检测）；`384` = 推荐（**2026-12-10 起默认**，由 512 下调：大图瞬时峰值 -38%、耗时 -20%）；范围 64~4096，超范围自动钳制；仅 onnx 引擎生效 |
| `rec.refine` | onnx 低置信度二次识别开关（`1` = 开；**2026-12-10 起默认 `1`**），仅 onnx 引擎生效。**生效时机分模式**：GUI 设置页勾选即时生效；CLI/HTTP/DLL 启动时读取一次，运行中改配置需重启进程 |
| `rec.refine_threshold` | 二次识别置信度阈值：低于该值的块触发放大重识别（范围 0.1~0.99，默认 `0.75`）。生效时机同 `rec.refine` |
| `rec.enhance` | onnx 低置信块定向增强预处理开关（`1` = 开；**2026-12-10 起默认 `1`**）：二次识别的 crop 先做「灰度化 + CLAHE 对比度增强」再进 rec，提升模糊/低对比度场景准确率；需配合 `rec.refine=1`，仅 onnx 引擎生效。生效时机同 `rec.refine` |
| `ai.refine_enabled` | 低置信块 AI 复核开关（`1` = 开；`0` = 关，**默认**；**2026-12-10 新增**）。开启后 onnx 主识别 + 二次识别之后置信度仍低于 `ai.refine_threshold` 的块裁成小图，一次性交给 AI 视觉模型重读并替换结果；复核块带 `reviewedByAI` 标记，状态栏与结果卡横幅提示复核块数。AI 是网络往返（秒级）且可能被幻觉改错，默认关闭；需 `ai.api_url` 已配置，仅 onnx 引擎生效。**未配置地址时自动跳过并在状态栏提示**（2026-12-10 提示补全，此前静默跳过）；设置页在开关开 + 地址空时就地黄字提醒。生效时机同 `rec.refine` |
| `ai.refine_threshold` | AI 复核触发阈值：低于该值的块才送 AI（范围 0.1~0.99，默认 `0.9`；**2026-12-10 新增**）。刻意高于 `rec.refine_threshold`（0.75）——实测 onnx 对糊图「自信地错」，字符级错误的块置信度仍 >0.88，0.5 阈值零触发；0.9 才能覆盖「高置信但错」的硬块。复核块会标记「AI 已复核」+ 横幅提示，可人工核对。生效时机同 `rec.refine` |
| `ai.refine_max_blocks` | 单次最多复核块数（范围 1~20，默认 `5`；**2026-12-10 新增**）。防止糊图一次送几十块，请求体与延迟失控；超出时按置信度取最低的 N 块。生效时机同 `rec.refine` |
| `rec.intra_threads` | ORT 推理线程数（`0` = 自动，默认）。**2026-12-10 起自动模式按 `min(逻辑核数, 8)` 显式设置**（`resolveIntraThreads`）——ORT 默认按全部逻辑核建常驻线程池，高核机器上会拖垮 GUI 响应；显式配置的值（`1~256`）原样使用、不受上限 8 覆盖。需重启引擎 |
| `rec.graph_opt` | ORT 图优化等级（`0` = ORT_ALL；`1` = 扩展 ORT_EXTENDED）。**2026-12-10 起默认 `1`**；需重启引擎 |
| `rec.arena_limit_mb` | ORT CPU 内存 arena 上限（MB）。**2026-12-10 起默认 `2048`**（`0` = 关闭上界恢复旧行为，不推荐）。`>0` 时引擎注册带上限的共享 arena 并关闭 session 默认 arena——大区域截图不再把私有字节一次性撑到数 GB 且不回落（实测 2048 上限下引擎常驻 ~35MB、识别峰值受控）；范围 256~16384；设置页「识别参数」卡可改（`set_arena_limit`），需重启引擎 |
| `paths.onnx_model_dir` | Onnx 模型目录（默认 `assets/models/PP-OCRv6_tiny`，含 `det/det.onnx`、`rec/rec.onnx`） |
| `paths.onnx_runtime` | Onnx `onnxruntime.dll` 路径（空时自动探测） |
| `external.cli.enabled` / `external.http.enabled` / `external.dll.enabled` | 外部入口开关（`1` = 开） |
| `external.http.port` / `external.http.bind` | HTTP 监听端口（须为 1~65535 纯数字）/ 绑定地址（非回环值触发令牌强制校验） |
| `external.http.token` | HTTP 服务访问令牌（≥8 位，非回环 bind 时必填，fail-closed；客户端经 `X-OCR-QF-Token` 头或 `?token=` 传递。传参优先级见 §5.1） |
| `external.http.interactive_capture` | HTTP 交互式截图开关（`1` = 允许客户端触发服务器屏幕框选截图；默认 `0` 关闭。**第二步覆盖层接入的开关**，第一版无头抓屏不受此开关限制） |
| `external.http.capture_timeout_sec` | 交互式截图等待用户框选的超时秒数（默认 `60`，合法域 `10~300`，超范围/非法值自动钳制回落；超时返回 `408`。仅 `interactive_capture=1` 时有意义） |
| `external.http.no_window` | HTTP 服务控制台窗口隐藏开关（`1` = 隐藏黑色控制台窗口；**默认 `1` 隐藏**，2026-12-10 起）。仅影响下一次启动的服务进程——GUI「启动服务」按钮与统一入口 `--http` 转发都读此键；排查问题时临时写 `0` 看窗口，或开 `diag.enabled=1` 写日志文件 |
| `external.http.follow_ui` | HTTP 服务跟随 UI 同开同关（`1` = 服务随 GUI 启动自动拉起、随 GUI 关闭自动停止；**默认 `0` 不跟随**，2026-12-10 新增）。受 `external.http.enabled` 授权开关约束；自动启动走端口预检与去重，失败静默。不跟随时服务需手动点「启动服务」且 GUI 退出后存活。修改后对下一次 GUI 启动生效 |
| `diag.enabled` | 诊断日志开关（`1` = 开；默认 `0`）。开启后写 exe 同目录 `OCR_qf_diagnose.log`，单文件超 2MB 自动轮转 |
| `security.allow_invalid_cert` | TLS 证书校验放宽开关（`0` = 默认严格校验，防中间人截获 API key；`1` = 仅企业代理/自签场景放宽，只影响 HTTPS） |
| `translate.*` / `ai.*` | 各翻译后端与 AI 服务商参数（URL / Key / 模型名） |

### 5.2 统一错误码 / 状态体系

CLI 退出码、DLL 返回值、HTTP `error_code` 使用同一套语义：

| 码 | CLI 退出码 | DLL 返回值 | HTTP 状态 | 含义 |
|---|---|---|---|---|
| `0` | 0 | `OQR_OK` | 200 | 成功 |
| `2` | 2 | `OQR_ERR_PARAM` | 400 | 参数 / 用法错误（CLI/DLL：未 init、空参；HTTP：缺字段、未知引擎/源） |
| `4` | 4 | `OQR_ERR_ENGINE` | 500 | OCR 引擎启动失败 |
| `5` | 5 | `OQR_ERR_OCR` | 500 | OCR 识别失败 |
| `6` | 6 | `OQR_ERR_TRANSLATE` | 502（`/translate`） | 翻译失败——**识别 JSON 仍完整返回**，`translation_ok:false` + `translation_error` |
| `7` | 7 | `OQR_ERR_INPUT` | 400 | 输入读取失败（文件不存在 / 剪贴板为空） |
| `8` | 8 | `OQR_ERR_CAPTURE` | 404 / 500 | 抓屏失败（`--capture-*` / `/capture` / `ocr_qf_capture*`：目标未找到→404，其余抓屏失败→500） |
| — | 1 | — | 404 / 500 | CLI 未分类异常；HTTP 未知路由 / 内部错误（含处理线程异常，服务存活） |

**翻译失败降级约定**（四形态一致）：翻译失败不丢弃识别结果——CLI/DLL 仍输出完整识别 JSON，HTTP 的 `/ocr*` 路由仍返回 200 + 识别数据（仅 `/translate` 单独路由返回 502）。

### 5.3 统一结果 JSON 字段

**OCR 类（CLI / `POST /ocr` / `POST /ocr_translate` / `ocr_qf_ocr_*` / GUI）**

| 字段 | 类型 | 说明 |
|---|---|---|
| `ok` | bool | 恒为 `true`（成功路径） |
| `input` | string | 输入描述（仅 CLI，如 `image:shot.png`、`capture:full`、`capture:window:记事本`、`capture:rect:0,0,800,600`；HTTP `/ocr_capture` 为 `capture:<source>`） |
| `engine` | string | 所用 OCR 引擎 |
| `translate_backend` | string | 所用翻译后端 |
| `original_text` | string | 识别结果 / 原文（块间换行拼接） |
| `blocks` | array | `[{text, confidence, box:[x,y,w,h]}, ...]`（纯文本输入时为空数组） |
| `has_confidence` | bool | 是否有置信度 |
| `confidence` | number | 各块置信度均值 |
| `translated_text` | string | 翻译结果（未翻译/失败时为空串） |
| `translation_ok` | bool | 翻译是否成功 |
| `translation_error` | string | 翻译失败原因（成功时为空串） |
| `engine_start_ms` / `ocr_ms` / `translate_ms` / `total_ms` | number | 各阶段耗时 |
| `timestamp` | string | 本地时间（ISO 8601） |

**翻译类（`POST /translate` / `ocr_qf_translate` / CLI `--text`）**：`ok` / `backend` / `original_text` / `translated_text` / `source_lang` / `target_lang` / `translate_ms`。

### 5.4 引擎与并发模型

- OCR 引擎（ai / onnx）启动约 0.3s（onnx 冷启动），**非线程安全**：HTTP 与 DLL 均用 `std::mutex` 对 OCR 调用串行化；翻译 / 网络 I/O 并行。
- **数据竞争防护**：HTTP 与 DLL 的每次调用取 `g_cfg` 本地副本修改参数，不触碰全局配置，并发调用互不污染。
- **异常隔离**：HTTP 处理线程异常被 `try/catch` 捕获转 500 响应，服务进程存活（已验证）；DLL 通过错误码 + 互斥保护，但异常仍可能影响宿主。

---

## 6. HTTP 形态（`ocr_qf_http.exe`）

### 6.1 设计思路

独立于 GUI 的常驻 HTTP 服务，用 **Winsock 原生 socket** 手写轻量 RESTful 服务，**零外部依赖**（只链接 `ws2_32` + `winhttp`）。与 CLI 的核心区别：**引擎常驻热缓存 + 多线程并发**。

### 6.2 优缺点

| 好处 | 说明 |
|---|---|
| **引擎热缓存** | 引擎只在首次请求时启动，之后复用，单次识别不再叠加初始化开销 |
| **真正并发** | 每连接一个线程；OCR 互斥串行，翻译 / 网络 I/O 完全并行 |
| **标准 HTTP 接口** | 任何语言 / 前端 / 手机 / 浏览器可调用（CORS `Access-Control-Allow-Origin: *` 已开放） |
| **进程隔离** | 与 GUI 完全独立 |
| **异常隔离** | 请求线程异常转 500 响应，**服务进程存活** |
| **数据竞争防护** | 每请求用 `g_cfg` 本地副本 |
| **零外部依赖** | 无第三方 HTTP 库，部署就是一个 exe |

| 局限 | 说明 |
|---|---|
| **引擎互斥串行** | OCR 本身不并行，高吞吐需多实例 / 多端口 |
| **需手动常驻** | 需手动启动（或挂 Windows 服务 / 计划任务），无守护重启 |
| **无鉴权** | 默认 `127.0.0.1`；`--bind 0.0.0.0` 暴露后无认证/限流，不要直接暴露公网 |
| **无 keep-alive** | 短连接模式（对本项目的大图请求影响很小） |
| **无 TLS** | 仅 HTTP 明文 |
| **请求体上限 32 MB** | 超大图会解析失败 |
| **接收超时 30 s** | 大 base64 上传慢于 30 s 会断开（实测 6 MB 正常） |
| **内存随请求累积** | 长时间高负载下内存高于 CLI 一次性模式 |
| **配置不热更新** | 改 `config.ini` 需重启（每请求可用 JSON 字段覆盖引擎/语言参数） |

### 6.3 启动与命令行

**三种启动方式**：

1. **GUI「外部入口」页点「启动服务」按钮**（2026-12-09 新增，最省事）：自动读 `config.ini` 的端口/地址，启动前做端口预检（被占用直接提示，不盲启），服务以独立进程运行（GUI 关闭后继续存活）。停止同理点「停止服务」。
2. **命令行直接起**：`ocr_qf_http.exe`
3. **统一入口转发**：`OCR_qf.exe --http`（受 `external.http.enabled` 开关约束）

```bash
ocr_qf_http.exe [--port <n>] [--bind <ip>] [--token <t> | --token-file <p>] [--config <path>]
```

| 参数 | 说明 | 默认 |
|---|---|---|
| `--port <n>` | 监听端口 | `config.ini` 的 `external.http.port`（缺省 `8080`） |
| `--bind <ip>` | 监听地址 | `config.ini` 的 `external.http.bind`（缺省 `127.0.0.1`，仅本机） |
| `--token <t>` | 访问令牌。**会出现在进程命令行里**，仅临时调试用 | 见下方优先级链 |
| `--token-file <p>` | 从文件读令牌（内容去首尾空白）。**推荐**：令牌不出现在进程命令行中。文件读取失败退出码 `2` | — |
| `--config <path>` | 配置文件 | `exe 目录/config.ini` |
| `--help` / `-h` | 显示帮助 | — |

> **令牌传参优先级**（高 → 低）：`--token-file` > 环境变量 `OCR_QF_HTTP_TOKEN` > `--token` > `config.ini` 的 `external.http.token`。
> 令牌长度不足 8 位时拒绝启动（退出码 `2`）。启动日志打印实际生效的**来源**，不打印令牌本身。

> **端口/地址/抓屏开关可在 GUI「外部入口」页修改**（`external.http.port` / `external.http.bind` / `external.http.interactive_capture` / `external.http.capture_timeout_sec` / `external.http.no_window` / `external.http.follow_ui`）；命令行 `--port` / `--bind` 显式传参时优先覆盖。改配置需重启服务。其中 `external.http.no_window=1`（**默认**）可隐藏 HTTP 服务的黑色控制台窗口（服务仍后台运行，仅无窗口可看）；`external.http.follow_ui=1` 可让服务随 GUI 同开同关（见 §5.1 配置表）。

> **认证（fail-closed）**：`--bind` 为非回环地址（如 `0.0.0.0`）时必须提供令牌（`--token` 或 `external.http.token`，≥8 字符），否则服务拒绝启动（退出码 `2`）。请求经 `X-OCR-QF-Token` 头或 `?token=` 查询串携带令牌；`/health` 与 `OPTIONS` 豁免。无令牌/令牌错误回 `401`；并发连接超 16 回 `503`。

启动成功输出：`OCR_qf HTTP API 已启动：http://<bind>:<port>` + 当前引擎/后端。退出码：`0` 帮助；`2` 参数错误或非回环绑定缺令牌；`1` socket 初始化失败或端口被占用。

### 6.4 路由

| 方法 | 路由 | 说明 |
|---|---|---|
| `GET` | `/health` | 健康检查 + 当前引擎/后端/翻译开关状态 |
| `POST` | `/ocr` | 图片 OCR（base64） |
| `POST` | `/translate` | 纯文本翻译 |
| `POST` | `/ocr_translate` | 图片 OCR + 翻译（组合） |
| `POST` | `/capture` | **服务器抓屏**，返回 base64 BMP + 尺寸（2026-12-09 新增，无头抓屏） |
| `POST` | `/ocr_capture` | **服务器抓屏 + 识别**（可选翻译）一步到位（2026-12-09 新增） |
| `OPTIONS` | `*` | CORS 预检 |
| 其他 | — | `404 Not Found` |

### 6.5 请求体（JSON）

| 字段 | 适用路由 | 说明 | 默认 |
|---|---|---|---|
| `image_base64` | `/ocr`、`/ocr_translate` | base64 编码的 PNG/BMP（**必填**） | — |
| `text` | `/translate` | 待翻译文本（**必填**） | — |
| `source` | `/capture`、`/ocr_capture` | 抓屏范围：`full` \| `window` \| `rect`（**必填**；`monitor` 在 HTTP 侧不注册，传入回 400） | — |
| `window` | `/capture`、`/ocr_capture` | `source=window` 时的标题子串（大小写不敏感，**必填**） | — |
| `rect` | `/capture`、`/ocr_capture` | `source=rect` 时的屏幕矩形，格式 `"x,y,w,h"`（四个逗号分隔整数，与 CLI `--capture-rect` 一致，**必填**） | — |
| `engine` | `/ocr`、`/ocr_translate`、`/ocr_capture` | `ai` \| `onnx`（`onnx` = 原生 C++ ONNX Runtime） | 读 `config.ini` |
| `backend` | `/translate` | `mymemory` \| `onlineapi` \| `localhttp` \| `llamacpp` | 读 `config.ini` |
| `source_lang` / `target_lang` | 全部 | 源 / 目标语言 | 读 `config.ini` |
| `translate` | `/ocr`、`/ocr_capture` | 是否附带翻译 | `false` |

> **`/capture` 响应**：`{"ok":true,"image_base64":"<base64 BMP>","width":N,"height":N,"format":"bmp"}`。字段名与 `/ocr` 的 `image_base64` 对称。

> 每请求的字段只作用于**该请求的本地配置副本**，不改变服务全局配置。

**响应**（成功 200）：字段见 §5.3。`GET /health` 返回 `{"ok":true,"status":"ok","engine":"...","translate_backend":"...","translate_enabled":true}`。

**错误响应**：失败响应体均为 `{"ok":false,"error":"<原因>","error_code":<int>}`。

| 场景 | HTTP 状态 | 说明 |
|---|---|---|
| 缺 `image_base64` / `text` / `source`、解码失败、未知引擎/后端/源、`rect` 格式非法、body 不完整 | `400` | 请求本身有问题 |
| 未知路由 | `404` | — |
| 抓屏目标未找到（窗口标题无匹配 / `monitor` 源） | `404` | `/capture`、`/ocr_capture` 专属 |
| 引擎启动失败 / OCR 失败 / 抓屏失败 / 处理线程异常 | `500` | 服务进程存活 |
| `/ocr*` 翻译失败（识别成功） | `200` | 识别数据完整，`translation_ok:false` + `translation_error` |
| `/translate` 翻译失败 | `502` | 上游翻译服务失败 |

### 6.6 调用示例

```bash
# 健康检查
curl http://127.0.0.1:8080/health
# 图片 OCR（base64 从文件生成）
B64=$(base64 -w 0 shot.png)
curl -s -X POST http://127.0.0.1:8080/ocr \
  -H "Content-Type: application/json" \
  -d "{\"image_base64\":\"$B64\",\"engine\":\"onnx\"}"
# 纯文本翻译
curl -s -X POST http://127.0.0.1:8080/translate \
  -d '{"text":"你好世界","backend":"mymemory","target_lang":"en"}'
# OCR + 翻译
curl -s -X POST http://127.0.0.1:8080/ocr_translate \
  -d "{\"image_base64\":\"$B64\",\"target_lang\":\"en\"}"
# 服务器抓屏（只抓图，返回 base64 BMP）
curl -s -X POST http://127.0.0.1:8080/capture \
  -d '{"source":"full"}'
# 抓屏 + 识别一步到位（可选翻译）
curl -s -X POST http://127.0.0.1:8080/ocr_capture \
  -d '{"source":"rect","rect":"0,0,800,600","engine":"onnx","translate":"true","target_lang":"en"}'
# 截取标题匹配的窗口
curl -s -X POST http://127.0.0.1:8080/ocr_capture \
  -d '{"source":"window","window":"记事本","engine":"onnx"}'
```

```python
import base64, json, urllib.request

def post(url, payload):
    req = urllib.request.Request(
        url, data=json.dumps(payload).encode("utf-8"),
        headers={"Content-Type": "application/json"})
    return json.loads(urllib.request.urlopen(req, timeout=120).read())

with open("shot.png", "rb") as f:
    b64 = base64.b64encode(f.read()).decode("ascii")

r = post("http://127.0.0.1:8080/ocr", {"image_base64": b64, "engine": "onnx"})
print(r["original_text"], r["confidence"])
```

```js
// 浏览器 JS（CORS 已开放）
const r = await fetch("http://127.0.0.1:8080/health");
const j = await r.json();
```

---

## 7. DLL 形态（`ocr_qf_api.dll`）

### 7.1 设计思路

独立于 GUI 的动态链接库，复用 `core / engines`，导出**纯 C ABI**（`extern "C"` + `__declspec(dllexport)`）——C/C++/Python ctypes/C# P/Invoke/.NET/Java JNI 均可调用，无需 C++ 运行时依赖（运行时 DLL 随 DLL 一起部署）。

### 7.2 优缺点

| 好处 | 说明 |
|---|---|
| **进程内调用，零 IPC 开销** | 直接函数调用，无子进程 fork、无 HTTP 序列化/网络往返；单次热调用实测 0.06s |
| **引擎常驻在宿主进程** | `init` 后引擎常驻，首次 OCR 2–10s，之后复用 |
| **跨语言** | C ABI 导出，任意语言可调用 |
| **宿主控制生命周期** | 宿主决定何时 `init` / `shutdown`，无需守护进程 / 端口管理 |
| **线程安全** | 引擎 + 配置互斥保护，每调用取配置本地副本 |
| **轻量** | DLL 约 182 KB，不携带 EUI-NEO/GUI 资源 |
| **错误码规范** | 0/2/4/5/6/7 + `ocr_qf_last_error()`；翻译失败仍返回识别 JSON（6） |

| 局限 | 说明 |
|---|---|
| **异常可能影响宿主** | 不如 CLI/HTTP 的进程隔离（已有互斥 + 错误码防护） |
| **CRT 运行时依赖** | /MD 动态 CRT，部署需 `vcruntime140.dll` + `msvcp140.dll` 与宿主同目录或在 PATH |
| **引擎互斥串行** | 与 HTTP 相同：多线程并发 OCR 排队 |
| **宿主需管理 DLL 加载** | `LoadLibrary`/`GetProcAddress`（动态）或链接期导入；退出前建议 `ocr_qf_shutdown()` |
| **配置不热更新** | `init` 读取一次；修改后需 `shutdown` + `init` 重载 |
| **部署体积** | 需维护四个产物 + 运行时依赖；DLL 场景要求它们与 DLL 同目录 |
| **无多实例隔离** | 单例语义，同一宿主共享一个引擎；多配置场景用 HTTP（多端口）或多进程 |
| **跨进程不可用** | 只在宿主进程内生效；跨进程调用回退到 HTTP |

### 7.3 接口（`dll/ocr_qf_api.hpp`）

**错误码宏**：`OQR_OK`(0) / `OQR_ERR_PARAM`(2) / `OQR_ERR_ENGINE`(4) / `OQR_ERR_OCR`(5) / `OQR_ERR_TRANSLATE`(6) / `OQR_ERR_INPUT`(7) / `OQR_ERR_CAPTURE`(8)。

**抓屏源常量**（`OqrCaptureRequest::source` 用，与 `core/screen_grab` 的 `grab::Source` 一一对应，用 `int` 常量便于宿主语言封送）：`OQR_CAPTURE_FULL`(0) 整屏 / `OQR_CAPTURE_WINDOW`(1) 按窗口标题 / `OQR_CAPTURE_RECT`(2) 指定矩形 / `OQR_CAPTURE_MONITOR`(3) 指定显示器序号（第一版未实现，返回 `OQR_ERR_CAPTURE`）。

```c
// ── 生命周期 ──
int  ocr_qf_init(const char* config_path);
// 加载配置并准备引擎上下文。config_path 为 NULL 时读 DLL 目录的 config.ini。
// 成功返回 0；config.ini 缺失时用内置默认路径（仍返回 0）。

void ocr_qf_shutdown(void);
// 释放引擎与全部资源。可重复调用（未初始化时空操作）。

// ── OCR ──
int  ocr_qf_ocr_image(const unsigned char* data, size_t data_len,
                      int do_translate, const char* target_lang,
                      char* out, size_t out_size, size_t* out_len);
// 识别图片字节（PNG/BMP）。do_translate 非 0 时附带翻译；
// target_lang 为 NULL/"" 时用配置默认。
// out 写入 UTF-8 JSON（无 NUL 结尾），*out_len 返回 JSON 实际长度
//（可能大于 out_size，此时 out 截断，按 out_size 读取）。

int  ocr_qf_ocr_file(const char* path, int do_translate, const char* target_lang,
                     char* out, size_t out_size, size_t* out_len);
// 便捷封装：读文件并识别；相对路径按 DLL 目录解析。文件读取失败返回 7。

// ── 抓屏（2026-12-09 新增，无头抓屏）──
// 抓屏请求 C 结构体（按值传递，字段平铺，无 std 类型）：
typedef struct OqrCaptureRequest {
    int source;          // OQR_CAPTURE_FULL/WINDOW/RECT/MONITOR 之一
    const char* window;  // source==WINDOW 时的标题子串（UTF-8，可为 NULL）
    int x, y, w, h;      // source==RECT 时的屏幕坐标与尺寸
    int monitor;         // source==MONITOR 时的显示器序号（第一版未实现）
} OqrCaptureRequest;

int  ocr_qf_capture(const OqrCaptureRequest* req,
                    unsigned char* out, size_t out_size, size_t* out_len);
// 按 req 抓屏，BMP 文件字节写入 out（二进制，非 JSON）。
// **不需要 ocr_qf_init**——抓屏与 OCR 引擎无关，未初始化也可调用。
// 返回：0 成功；2 参数错误（req/out/out_len 为空、source 未知）；8 抓屏失败。

int  ocr_qf_capture_ocr(const OqrCaptureRequest* req, int do_translate,
                        const char* target_lang, char* out, size_t out_size, size_t* out_len);
// 抓屏 + 识别一步到位（内部走 ocr_qf_capture + ocr_qf_ocr_image）。
// 结果 JSON 写入 out（与 ocr_qf_ocr_image 同格式），input 字段为 "capture:<source>"。
// **要求先 ocr_qf_init**（识别需要引擎）。do_translate/target_lang 语义同 ocr_qf_ocr_image。
// 返回：0 成功；2 参数错误/未初始化；4 引擎启动失败；5 OCR 失败；6 翻译失败（识别 JSON 仍写入）；8 抓屏失败。

// ── 翻译 ──
int  ocr_qf_translate(const char* text, const char* src_lang, const char* tgt_lang,
                      char* out, size_t out_size, size_t* out_len);
// 纯文本翻译；src/tgt 为 NULL/"" 时用配置默认。失败返回 6，详情见 ocr_qf_last_error()。

// ── 杂项 ──
int  ocr_qf_version(char* out, size_t out_size);
// 版本 JSON，如 {"tool":"ocr_qf_dll","version":"v1.0.6"}。
// 版本号来自 kAppVersion（config/app_config.hpp），与 GUI/CLI 同源。

const char* ocr_qf_last_error(void);
// 最近一次错误描述（UTF-8）。指针仅在下次调用前有效，需自行拷贝。
```

**返回值约定**（所有函数）：`0` 成功（out 有完整 JSON）；`2` 参数错误（未 init / 空指针 / 空缓冲区）；`4` 引擎启动失败；`5` OCR 识别失败；`6` 翻译失败（**识别 JSON 仍完整写入 out**）；`7` 输入读取失败；`8` 抓屏失败（`ocr_qf_capture*`，详情见 `ocr_qf_last_error()`）。成功 JSON 字段见 §5.3。

### 7.4 使用示例

**C++ 宿主（动态加载）**

```cpp
HMODULE dll = LoadLibraryA("ocr_qf_api.dll");
int (*init)(const char*) = (int (*)(const char*))GetProcAddress(dll, "ocr_qf_init");
int (*ocrFile)(const char*, int, const char*, char*, size_t, size_t*) =
    (int (*)(const char*, int, const char*, char*, size_t, size_t*))GetProcAddress(dll, "ocr_qf_ocr_file");

init(nullptr);
char out[65536]; size_t len = 0;
int rc = ocrFile("shot.png", 1, "en", out, sizeof(out), &len);
if (rc == 0) {
    // out 是 UTF-8 JSON，解析 original_text / translated_text
}
ocr_qf_shutdown();
FreeLibrary(dll);
```

**抓屏调用（C ABI）**——`ocr_qf_capture` 不需要 init，`ocr_qf_capture_ocr` 需要：

```c
#include "dll/ocr_qf_api.hpp"

// 只抓屏（无需 init）：BMP 字节直接拿去做别的
OqrCaptureRequest req = {OQR_CAPTURE_RECT, NULL, 0, 0, 800, 600, 0};
unsigned char bmp[1 << 22]; size_t bmpLen = 0;
int rc = ocr_qf_capture(&req, bmp, sizeof(bmp), &bmpLen);
if (rc == 0) { /* bmp[0..bmpLen) 是 BMP 文件字节 */ }

// 抓屏 + 识别（需先 init）：JSON 一步到位
ocr_qf_init(NULL);
char json[65536]; size_t jsonLen = 0;
rc = ocr_qf_capture_ocr(&req, 1, "en", json, sizeof(json), &jsonLen);
if (rc == 0) { /* json 是识别 JSON，input 字段为 "capture:rect" */ }
ocr_qf_shutdown();
```

**Python（ctypes）**——注意：`WinDLL` 需绝对路径；字符串参数须传 `bytes`。

```python
import ctypes, json

dll = ctypes.WinDLL(r"build/ocr_qf_api.dll")
dll.ocr_qf_init.argtypes = [ctypes.c_char_p]
dll.ocr_qf_init.restype = ctypes.c_int
dll.ocr_qf_ocr_file.argtypes = [ctypes.c_char_p, ctypes.c_int, ctypes.c_char_p,
                                ctypes.c_char_p, ctypes.c_size_t, ctypes.POINTER(ctypes.c_size_t)]
dll.ocr_qf_ocr_file.restype = ctypes.c_int

buf = ctypes.create_string_buffer(65536)
ln = ctypes.c_size_t(0)
dll.ocr_qf_init(None)

rc = dll.ocr_qf_ocr_file(b"shot.png", 1, b"en", buf, len(buf), ln)
if rc == 0:
    data = json.loads(buf.raw[:ln.value])
    print(data["original_text"], data["translated_text"])
elif rc == 6:
    print("识别成功，翻译失败:", dll.ocr_qf_last_error().decode())

dll.ocr_qf_shutdown()
```

**C#（P/Invoke）**

```csharp
class OcrQf {
    [DllImport("ocr_qf_api.dll", CallingConvention = CallingConvention.Cdecl)]
    public static extern int ocr_qf_init(string configPath);
    [DllImport("ocr_qf_api.dll", CallingConvention = CallingConvention.Cdecl)]
    public static extern int ocr_qf_ocr_file(string path, int doTranslate,
        string targetLang, byte[] outBuf, int outSize, out int outLen);
    [DllImport("ocr_qf_api.dll", CallingConvention = CallingConvention.Cdecl)]
    public static extern void ocr_qf_shutdown();
}
```

### 7.5 配置要点

- `ocr_qf_init(nullptr)` 读 **DLL 目录**的 `config.ini`；可传任意路径重载。
- 相对路径按 DLL 目录解析——DLL 必须与 `runtime/python/`、`engines/`、`assets/models/` 同目录。
- 生命周期：`init` → 任意次 OCR/翻译 → `shutdown`；`shutdown` 后调用返回 2，可重新 `init`。
- 缓冲建议：识别 JSON 可能较大，out 缓冲区 ≥ 64 KB；`*out_len` 返回实际长度，超长截断。

---

## 8. 构建与部署

### 8.1 构建环境

- Windows（Windows SDK 10.0.26100.0）
- MSVC 14.51.36231（Visual Studio 2022 Insiders）
- Ninja 构建工具（`~/.workbuddy/binaries/python/envs/default/Scripts/ninja.exe`）
- CMake 3.14+
- EUI-NEO v0.6.7 二进制 SDK（**仅 GUI 目标 `OCR_qf` 需要**，可用 `-DOCRQF_BUILD_GUI=OFF` 跳过，见 §8.5）

### 8.2 构建命令

```bash
# 1. 导出 MSVC / SDK 环境变量（以 VS Insiders 为例）
export MSVC="E:/Functional/Microsoft Visual Studio/Insiders/VC/Tools/MSVC/14.51.36231"
export SDK="C:/Program Files (x86)/Windows Kits/10"
export PATH="$MSVC/bin/HostX64/x64:$SDK/bin/10.0.26100.0/x64:$PATH"
export INCLUDE="$MSVC/include;$SDK/Include/10.0.26100.0/ucrt;$SDK/Include/10.0.26100.0/um;$SDK/Include/10.0.26100.0/shared"
export LIB="$MSVC/lib/x64;$SDK/Lib/10.0.26100.0/ucrt/x64;$SDK/Lib/10.0.26100.0/um;$SDK/Lib/10.0.26100.0/shared"

# 2. 配置（CMake 4.4 + VS Insiders 下必须显式传 /MD /EHsc，
#    否则链接 EUI-NEO 静态库会报 __imp_* 未解析 / LNK2038）
mkdir -p build && cd build
MSYS2_ARG_CONV_EXCL="*" cmake -G Ninja -DCMAKE_CXX_FLAGS="/MD /EHsc" ..
# 无 EUI-NEO SDK 的环境（如 CI runner）改传：
# MSYS2_ARG_CONV_EXCL="*" cmake -G Ninja -DCMAKE_CXX_FLAGS="/MD /EHsc" -DOCRQF_BUILD_GUI=OFF ..

# 3. 构建（按需选择目标）
ninja OCR_qf          # GUI（EUI-NEO，需 /MD 对齐 EUI-NEO 静态库）
ninja ocr_qf_cli      # CLI
ninja ocr_qf_http     # HTTP 服务
ninja ocr_qf_api      # DLL
ninja ocr_qf_dll_test # DLL 验证宿主
ninja ocr_qf_bench    # 分段性能基准（start/recognize/stop 三段计时）
ninja tests           # 一次编译全部 18 个单元测试（CI 用同一目标）

# 4. 跑测试
ctest --output-on-failure        # 本地 dll 齐全 18/18；CI（无 dll）16/16，详见 docs/TESTING.md §3
```

**CMake 目标要点**（`CMakeLists.txt`）：
- **`OCR_qf`（GUI）**：`target_compile_options(OCR_qf PRIVATE /MD)` 对齐 EUI-NEO 静态库（MD_DynamicRelease），消除 LNK2038 RuntimeLibrary 不匹配（MT vs MD）；`eui_neo_configure_app(OCR_qf)` 注入 SDK（`app_main.cpp`、`eui::neo`、资源拷贝、MSVC 子系统）；链接 `winhttp shell32 gdiplus psapi ocr_qf_screen_grab ${OCRQF_OPENCV_LIB}`。
- **`ocr_qf_cli` / `ocr_qf_http` / `ocr_qf_api`（SHARED）/ `ocr_qf_bench`**：均只含 `core + engines`（不链接 EUI-NEO），并链接 `ocr_qf_common`（公共编译面）与 `ocr_qf_screen_grab`（无头抓屏静态库），外加 `winhttp`（HTTP 另加 `ws2_32`；bench 另加 `psapi`）与 `${OCRQF_OPENCV_LIB}`（`engines/onnx/runtime/opencv_world455.lib`，静态链接，运行期依赖 `opencv_world455.dll`）。
- **OnnxEngine 源码**：`engines/onnx/ort_engine.cpp` + `engines/onnx/deps/src/pyclipper/clipper.cpp`（ORT C API 动态加载 + pyclipper 多边形裁剪）。
- **`ocr_qf_common`（INTERFACE 库，2026-12-13 收敛）**：include root + deps/include、`/utf-8`、`NOMINMAX` 只写一次，所有非 GUI 目标（外壳 / 测试 / 生成器）链接它，保证中文字符串编码与 `min/max` 宏冲突；GUI 目标不链接、保持显式标志。
- **`tests`（聚合目标）**：`add_custom_target(tests DEPENDS ${OCRQF_TEST_TARGETS})`，一次编译 18 个测试可执行文件。与 `ctest` 分工——**目标只管编译，ctest 只管运行**。不含 `capture_*`（依赖真实鼠标输入）与 `ocr_qf_dll_test`（需引擎运行时 + 测试图）。`screen_grab_test`（无头抓屏）已纳入聚合目标。
- **`OCRQF_BUILD_GUI`（开关，默认 `ON`）**：见 §8.5。

### 8.3 部署目录结构（扁平布局）

```
build/
├── OCR_qf.exe           # 统一入口：默认 GUI，--cli / --http 分发（需 EUI-NEO）
├── ocr_qf_cli.exe       # CLI（由 OCR_qf.exe --cli 转发调用）
├── ocr_qf_http.exe      # HTTP 服务（由 OCR_qf.exe --http 转发调用）
├── ocr_qf_api.dll       # DLL（需 vcruntime140.dll + msvcp140.dll）
├── ocr_qf_api.lib       # DLL 导入库（静态链接宿主用）
├── ocr_qf_dll_test.exe  # DLL 验证宿主
├── ocr_qf_bench.exe     # 分段性能基准（可选）
├── config.ini           # 配置文件（外部入口开关 / HTTP 端口地址 / 引擎路径）
├── onnxruntime.dll      # Onnx 引擎动态库
├── onnxruntime_providers_shared.dll  # Onnx 引擎共享库
├── opencv_world455.dll  # OpenCV 运行时（OnnxEngine 静态链接 + GUI 依赖）
├── vcruntime140.dll / msvcp140.dll  # MSVC 运行时（DLL 场景必需）
└── assets/models/       # 模型文件（含 PP-OCRv6_tiny 的 det/rec.onnx）
```

> **扁平布局约定**：`baseDir = exeDir()`，相对路径（`assets/models/...`、`onnxruntime.dll`、`opencv_world455.dll`、`config.ini`）一律按 exe/dll 所在目录解析。exe/dll/config.ini/assets 必须同级。
>
> **GUI**：额外需 `opencv_world455.dll`（静态链接运行期依赖）+ `onnxruntime.dll` + 模型目录，与 exe 同目录。
> **DLL**：额外需 `vcruntime140.dll` + `msvcp140.dll`（MSVC 14.51 运行时），且全部运行时目录与 DLL 同目录。
> **Onnx 引擎**：需 `onnxruntime.dll`（`paths.onnx_runtime` 可指定，空时自动探测）+ `opencv_world455.dll`；`paths.onnx_model_dir` 需含 `det/det.onnx` 与 `rec/rec.onnx`。

### 8.4 已知注意事项

- `ocr_qf_cli.exe` 双击闪退属正常（无参数 → 帮助 + exit 2）。
- 翻译后端依赖外网（mymemory 等）；无外网时识别正常，翻译返回 6 / 502，识别 JSON 仍完整。
- 引擎互斥串行：CLI/HTTP/DLL 的 OCR 调用在同一实例上串行，高吞吐需多实例。
- `cmake --build` 在 VS Insiders 2026 下有 MSBuild 问题，直接用 `ninja`。
- 全量构建（`ninja` 不带目标）才会编译 GUI 目标；`/W4` 警告核查必须跑全量——只跑局部 `--target` 会漏掉 GUI 编译单元的警告。

### 8.5 GUI 构建开关 `OCRQF_BUILD_GUI`

GUI 目标 `OCR_qf` 是全项目**唯一**依赖 EUI-NEO 的目标（`eui_neo_configure_app`），其余目标（cli / http / dll / bench / 18 个测试）都不链接它。但 `find_package(EuiNeo ...)` 在 **configure 阶段**就生效——SDK 缺失时整个工程无法配置，连测试都跑不起来。

| 取值 | 行为 |
|---|---|
| `ON`（默认） | 本机构建行为不变：查找 SDK 并构建 `OCR_qf.exe` |
| `OFF` | 跳过 `find_package` 与整个 GUI 目标块，只构建 `core` + `engines` 相关的 cli/http/dll/bench/18 个测试。**不生成 `OCR_qf.exe`** |

```bash
cmake -G Ninja -DCMAKE_CXX_FLAGS="/MD /EHsc" -DOCRQF_BUILD_GUI=OFF ..
```

- SDK 路径可用 `-DEUI_NEO_DIR=<path>` 覆盖（默认指向本机的 `EUI-NEO-v0.6.7-windows-x64-sdk`）。
- 开关为 `ON` 却找不到 SDK 时按 `REQUIRED` **显式失败**，不静默跳过——静默跳过会产出一个「没有 GUI 的可执行文件」，比直接报错更难排查。
- **CI 用的就是 `OFF`**：GitHub runner 上拿不到这个约 28MB 的私有 SDK。代价是 **GUI 代码不参与 CI 回归**，`app/` 下（`main.cpp` / `ui_*.cpp` / `screen_capture.cpp` / `tray.cpp` / `launcher.cpp`）的编译错误须靠本地全量构建发现，GUI 行为变更须手动冒烟。核心逻辑（约 21k 行中的绝大部分）仍被 CI 完整覆盖。

---

## 9. 性能对比（onnx 冷启动优势）

| 引擎 | 冷启动（start） | OCR 识别（recognize） | 说明 |
|---|---|---|---|
| `onnx` | **~308ms** | ~200ms | 原生 C++ ORT 动态加载 |
| `ai` | 0ms | ~4000ms | 依赖外部 LLM 服务（网络延迟为主） |

> 热调用（引擎常驻复用）实测 0.06s。
>
> 分段计时用 `ocr_qf_bench.exe --image <png> --runs N`（直接调用引擎 start/recognize/stop，CLI/HTTP/DLL 门面每次进程都重载模型无法分段）。

---

## 10. 目录结构

```
OCR_qf/
├── app/              # GUI 入口 + 截图管线 + 统一入口
│   ├── launcher.cpp        # OCR_qf.exe：默认 GUI，--cli / --http 转发
│   ├── main.cpp            # EUI-NEO GUI 入口：compose 骨架 + 侧边栏 + 单实例
│   ├── ui/                 # GUI 页面与构件（ui_state / ui_flow / ui_widgets / 三个页面）
│   ├── screen_capture.cpp/.hpp  # 屏幕截图 + 覆盖窗（选区外暗化 kDim=150；2026-12-15 起选区直抓）
│   ├── tray.cpp            # 自写 Win32 系统托盘（中文菜单「显示/重启/退出」、左键恢复）
│   ├── instance_control.cpp/.hpp  # 单实例控制（互斥体/窗口激活/重启交接）
│   └── diag_log.hpp        # 诊断日志
├── core/             # 核心逻辑（CLI/HTTP/DLL 共用）
│   ├── session.cpp/.hpp    # 门面：统一 runOcr / runTranslate / JSON / OcrSession（引擎常驻 + 互斥锁）
│   ├── ocr_engine.cpp/.hpp  # OCR 引擎调度（createOcrEngine 工厂）
│   ├── translator.cpp/.hpp  # 翻译后端调度
│   ├── types.hpp        # 公共类型定义（OcrResult / 阅读顺序排序 / 分段渲染）
│   ├── text_fix.cpp/.hpp   # OCR 文本后处理（l/1 混淆检测）
│   ├── refine_select.hpp   # 二次识别候选选择与合并纯逻辑（低置信块筛选 / 更可信才替换 / 增强预处理开关透传）
│   ├── block_dedup.hpp     # 分块后文本级重复框去重纯逻辑（空白归一化 / 几何近似判定 / 高置信保留）
│   ├── ctc_decode.hpp      # CTC 解码纯逻辑（blank/相邻重复合并 / 置信度均值）
│   ├── refine_crop.hpp     # 二次识别放大裁剪矩形几何（中心扩展 / 越界裁剪）
│   ├── cli_utils.cpp/.hpp   # 共享工具函数（resolvePath / fileExists）
│   └── screen_grab/        # 无头抓屏模块（2026-12-09 新增，CLI/HTTP/DLL 共用）
│       └── screen_grab.hpp/.cpp  # grabScreenRegion / clampRect / regionToBmp / findWindowRect / grabFullScreen
├── engines/          # OCR + 翻译引擎实现（注册表模式）
│   ├── ai/             # AI 大模型（多服务商）
│   ├── onnx/           # Onnx OCR（原生 C++ ORT，无 Python 子进程）
│   │   ├── ort_engine.cpp/.hpp  # 引擎实现（ORT C API 动态加载 + det/rec 管线 + 分块检测 + 二次识别）
│   │   ├── det_tile.cpp/.hpp    # det 分块滑窗纯几何辅助（分块规划 / 多边形 IoU / 跨块去重）
│   │   ├── enhance_crop.hpp     # 低置信块定向增强预处理纯逻辑（灰度化 + CLAHE）
│   │   ├── char_dict.hpp        # 6906 维 CTC 字符字典
│   │   ├── deps/                # ORT/OpenCV 头文件 + pyclipper 源码
│   │   ├── runtime/             # onnxruntime.dll + opencv_world455.dll/lib
│   │   └── README.md            # onnx 引擎说明（设计 / 管线 / 分块 / 性能 / 验证）
│   └── translate/      # 翻译后端（MyMemory/OnlineApi/LocalHttp/LlamaCpp）
├── bench/            # 分段性能基准
│   └── bench_main.cpp   # ocr_qf_bench：start/recognize/stop 三段计时
├── config/           # 配置解析
│   └── app_config.cpp/.hpp  # AppConfig 读写 + validateConfig 集中钳制
├── cli/              # CLI 命令行工具
│   └── main.cpp
├── http/             # HTTP API 服务
│   └── main.cpp
├── dll/              # DLL 动态链接库
│   ├── ocr_qf_api.hpp   # 导出接口（纯 C ABI）
│   ├── ocr_qf_dll.cpp   # DLL 实现
│   └── test_dll.cpp     # 验证宿主
├── assets/           # 模型文件、字体
├── tools/            # 测试图生成器与辅助工具
│   ├── test_ai_refine.cpp     # AI 复核无人值守实测（CMake 目标 test_ai_refine）
│   ├── make_big_test.cpp / make_blur_test.cpp / make_hard_test.cpp  # 各类测试图生成器
│   ├── make_lowcontrast_img.cpp  # 低对比度测试图生成（rec.enhance 端到端验证用）
│   ├── make_repeat_test_img.cpp  # 连续重复字符测试图（CTC 解码回归验证；2026-12-13 自 app/ 迁入）
│   └── make_ico.py / palette_check.py / probe_vlm.py  # 辅助脚本
├── tests/            # 测试（2026-12-13 起不再混居 app/）
│   ├── unit/              # 18 个纯逻辑单元测试（ctest 回归；tests 聚合目标一次编译）
│   └── interactive/       # 3 个截图管线交互测试（capture / capture_cancel / capture_phys，需桌面会话，手动跑）
├── docs/             # 文档
│   ├── USAGE_GUIDE.md    # 本文：四种形态完整使用指南（主使用文档）
│   ├── ARCHITECTURE.md   # 架构文档：分层 / 模块 / 数据流 / 关键常量
│   ├── API_REFERENCE.md  # API 参考：HTTP 路由 / DLL 纯 C ABI / CLI 参数完整契约
│   ├── TESTING.md        # 测试文档：单元测试清单、ctest 运行方式、CI 覆盖范围
│   ├── DEVELOPMENT.md    # 开发指南：仓库布局 / 构建 / 测试 / 提交约定 / 已知坑
│   ├── decisions-engine-path.md  # 决策记录：引擎路径存原始相对值
│   └── decisions-capture-capability.md  # 决策记录：无头抓屏能力接入（第一步/第二步方案）
├── config.ini        # 默认配置
└── CMakeLists.txt    # 构建配置（含 OCRQF_BUILD_GUI 开关与 tests 聚合目标）
```

---

## 11. 相关文档

| 文档 | 内容 |
|---|---|
| [`../QuickStart.md`](../QuickStart.md) | 快速上手：5 分钟跑通四种形态 |
| 本文 `USAGE_GUIDE.md` | 四种形态完整使用指南（GUI/CLI/HTTP/DLL 同等深度 + 统一约定 + 构建部署 + 性能） |
| [`ARCHITECTURE.md`](ARCHITECTURE.md) | 架构文档：分层设计、GUI 模块拆分、数据流、线程模型、关键常量 |
| [`API_REFERENCE.md`](API_REFERENCE.md) | **API 参考**：HTTP 路由 / DLL 纯 C ABI / CLI 参数的完整契约、错误码、响应 JSON 字段表 |
| [`TESTING.md`](TESTING.md) | 测试文档：单元测试清单、`ctest` 构建与运行方式、CI 覆盖范围与已知缺口 |
| [`decisions-engine-path.md`](decisions-engine-path.md) | 决策记录：引擎路径存「原始相对值」，仅在真正使用时解析 |
| [`decisions-capture-capability.md`](decisions-capture-capability.md) | 决策记录：无头抓屏能力接入（第一步无头抓屏已落地，第二步覆盖层接入方案定稿） |
| [`engines/onnx/README.md`](../engines/onnx/README.md) | Onnx 引擎说明（设计、依赖、det/rec 管线、分块检测、二次识别、性能、验证） |
