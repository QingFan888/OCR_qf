# OCR_qf 架构文档

> 本文档描述 OCR_qf 的**分层架构、模块划分、数据流与线程模型**，以及各层的关键常量与设计决策。
> 面向：需要理解代码结构、新增功能或排查问题的开发者。
>
> 相关文档：[`USAGE_GUIDE.md`](USAGE_GUIDE.md)（使用指南）、[`TESTING.md`](TESTING.md)（测试）、[`engines/onnx/README.md`](../engines/onnx/README.md)（onnx 引擎细节）。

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
                 │  engines/{tiny,paddle,ai,onnx}                │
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
| **配置层** | `config/app_config.{hpp,cpp}` | `AppConfig`（引擎/后端/路径/UI/外部开关/分块/二次识别），`loadConfig`/`saveConfig` 读写 `config.ini`（key=value，37 个 key） |
| **门面层** | `core/session.{hpp,cpp}` | `loadRuntimeConfig`（按 baseDir 解析相对路径）、`runOcr`/`runTranslate`、JSON 序列化、`OcrSession`（引擎常驻 + `std::mutex` 互斥） |
| **引擎层** | `core/ocr_engine.cpp`、`core/translator.cpp` | `createOcrEngine(cfg)` 按 `EngineType` 工厂分发到 4 引擎；翻译后端同理 |
| **引擎实现** | `engines/{tiny,paddle,ai,onnx}` | 各自实现 `IOcrEngine`；onnx 另有 `det_tile.*` 纯几何辅助 |
| **后处理** | `core/types.hpp`、`core/text_fix.cpp` | `OcrResult`（阅读顺序排序 `sortInReadingOrder`、分段渲染 `buildSegmented`）、`looksLikeOneForEll`（l/1 混淆检测） |
| **外壳层** | `app/`（GUI）、`cli/`、`http/`、`dll/` | 四种形态各自的入口，复用核心层 |

### 2.1 配置键（`config/app_config.cpp`）

`AppConfig` 共 37 个 key，全部在 `loadConfig`/`saveConfig` 中成对出现。关键分组：

| 分组 | key | 说明 |
|---|---|---|
| 引擎 | `engine`、`ai.provider`、`paths.*` | 引擎选择与路径（相对路径按 exe/DLL 目录解析） |
| 翻译 | `translate.*` | 后端选择 + 各后端参数（URL/Key/模型） |
| 界面 | `ui.*` | `auto_copy` / `font_size` / `tray_on_close` / `toast_*` |
| 检测 | `det.tile_size` | onnx 分块检测块大小（0=关闭，推荐 512，64~4096） |
| 识别 | `rec.refine`、`rec.refine_threshold` | onnx 低置信度二次识别开关（默认关）与阈值（默认 0.75，0.1~0.99） |
| 外部入口 | `external.*` | CLI/HTTP/DLL 开关 + HTTP 端口/绑定地址 |

> **路径不污染原则**（见 `docs/decisions-engine-path.md`）：`cfg` 保留**原始相对值**；仅在真正需要绝对路径处（引擎可用性检测、`doWork` 启动引擎）用 `resolvedEnginePaths()` 临时解析。`saveConfig` 永远写相对值，config.ini 不被绝对路径污染，目录搬迁后仍可用。

---

## 3. GUI 模块（`app/`）

### 3.1 代码组织（2026-12-07 拆分）

原 `app/main.cpp` 1900+ 行混杂全部 GUI 逻辑，已按职责拆分；`main.cpp` 仅保留入口 + compose 骨架 + 侧边栏（约 325 行）：

| 文件 | 职责 |
|---|---|
| `app/main.cpp` | 入口：`dslAppConfig`（托盘开关读取、单实例互斥体）、`compose` 骨架、侧边栏、三个 `renderXxxPage()` 分派 |
| `app/launcher.cpp` | 统一入口 `OCR_qf.exe`：默认 GUI，`--cli` / `--http` 用 `CreateProcessW` 转发（透传 stdout/退出码） |
| `app/tray.cpp` | 自写 Win32 系统托盘（`NIF_MESSAGE` 回调模式，中文菜单，左键恢复），shadow 掉 SDK 内置托盘 |
| `app/screen_capture.{hpp,cpp}` | 屏幕截图 + 框选覆盖窗（支持取消） |
| `app/ui/ui_state.{hpp,cpp}` | `AppState` / `RenderState`、状态锁 `g_stateMtx`、引擎缓存 `g_engine`、配置加载、`engineAvailable` 检测、阈值常量 |
| `app/ui/ui_flow.{hpp,cpp}` | `runFlow` / `doWork`（OCR 主流程）、剪贴板、Toast 弹窗、刷新线程 |
| `app/ui/ui_names.hpp` | 引擎/后端/输入源名称表（`inline constexpr`） |
| `app/ui/ui_widgets.{hpp,cpp}` | 通用构件：`addCard` / `addInfo`（ⓘ 提示浮层）/ `addInput` / `addCheckboxWithTip`、`Style`、`SetCtx` |
| `app/ui/ui_recognize_page.{hpp,cpp}` | 识别页：结果卡片、警示横幅、分段渲染、复制按钮、性能磁贴 |
| `app/ui/ui_settings_page.{hpp,cpp}` | 设置页：界面 / AI / 引擎路径（含分块检测）/ 翻译参数 |
| `app/ui/ui_external_page.{hpp,cpp}` | 外部入口页：CLI / HTTP / DLL 开关、HTTP 端口地址 |

### 3.2 页面渲染约定

- 统一接口 `renderXxxPage(eui::Ui& ui, const RenderState& rs, AppState& live, const widgets::Style& style, float inW)`。
- `rs` 是渲染快照（只读，`compose` 开头一次性拷贝）；`live` 是真实状态（写回时加 `g_stateMtx` 锁）。
- 构件回调（`onChange`/`onClick`）通过 `SetCtx{&live, tipZ, refresh}` 承载状态指针、tip 计数器与是否刷新。
- **线程规则**：渲染线程只读快照；交互线程写回加锁；绝不把锁跨 OCR/翻译耗时调用持有。

### 3.3 单实例与托盘

- **单实例**：`dslAppConfig()`（SDK 最早可控注入点）用命名互斥体 `Local\OCR_QF_SingleInstance` 检测；已有实例时按窗口标题前缀 `OCR QF` 找到并激活，新进程 `ExitProcess(0)`。
- **托盘**：`ui.tray_on_close=1`（默认）时点「X」缩进托盘，托盘右键「退出」才退出；开关在**下次启动**生效（SDK 在窗口/托盘初始化前读取）。

---

## 4. 核心数据流

### 4.1 OCR 识别管线（onnx 引擎为例）

```
图像（文件/剪贴板/截图）
  → OcrSession::runOcr（门面：加载配置、启动引擎、计时）
  → OnnxEngine::recognize(img)
      ├─ det：整图 或 分块滑窗（det.tile_size>0 且 宽/高>1200px）
      │    分块：planTiles(边长=tile, 重叠=tile/4) → 每块原分辨率过 det.onnx
      │         → 偏移映射回原图 → dedupByIou(IoU 0.3 贪心 NMS) 去重
      │    整图：detResize(960 上限) → det.onnx → DB 后处理（unclip 1.4）
      ├─ cropQuad：多边形 → 4 顶点 → 透视矫正 → 竖排 rot90
      ├─ rec：crop → resize(H=48) → rec.onnx → CTC 贪心解码（6906 维字典）
      ├─ 组装 OcrResult.blocks（text / bbox / confidence）
      └─ 二次识别（rec.refine 开启时）：低置信块放大 2 倍重识别，
           合并为一次 rec 批处理，更可信才替换（高置信块直通零开销）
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
| `det.tile_size`（配置） | 0（默认关闭） | 分块边长；推荐 512；范围 64~4096，超范围钳制 |
| `kTileMin` | 64 | 分块最小边长（小于则不分块） |
| `kTileMax` | 4096 | 分块最大边长 |
| `kTileMinDim` | 1200 | 触发门槛：图宽或高 > 1200px 才分块 |
| `kTileDedupIou` | 0.3 | 跨块去重 IoU 阈值（贪心 NMS，保留置信度高者） |
| 重叠 | tile/4 | 分块重叠量（`planTiles`），保证跨块文字至少被一块完整覆盖 |

> 分块只作用于 det 阶段：每块以**原始分辨率**进 det（≤960px 时跳过二次缩放），绕开整图 960px 缩放导致的小字漏检；rec 阶段不变（crop 后本来就到 48px 高）。

### 6.2b 低置信度二次识别（`engines/onnx/ort_engine.cpp` + `core/refine_select.hpp`）

| 常量 | 值 | 说明 |
|---|---|---|
| `rec.refine`（配置） | false（默认关闭） | 低置信度二次识别总开关 |
| `rec.refine_threshold`（配置） | 0.75 | 触发阈值；范围 0.1~0.99，超范围钳制 |
| `kRefineMinCropSide` | 20 | 块外接矩形任一边 < 20px 不放大（放大只会引入插值噪声） |
| 放大倍数 | 2.0 | 低置信块 crop 中心扩展 2 倍后重新透视识别 |

> 流程：首次识别逐块得到行级置信度（CTC 选中字符最大概率均值）→ `selectRefineBlocks` 筛出「置信度 < 阈值 且 crop ≥ 20px」的块 → 每块以块外接矩形为中心放大 2 倍重新 crop → 全部低置信块**合并为一次 rec 批处理**（避免逐块调用开销）→ `applyRefineBlocks` 仅当二次结果**更可信**才替换文本与置信度（几何保留首次值）。高置信块直通零开销；总识别调用 ≤2 次；二次识别失败静默保留首次结果。

### 6.3 GUI 阈值（`app/ui/ui_state.hpp`）

| 常量 | 值 | 说明 |
|---|---|---|
| `kLowConfidenceThreshold` | 0.75 | 平均可信度低于此值 → 结果卡黄色警示横幅 |
| `kBlockLowConfidenceThreshold` | 0.75 | 单块置信度低于此值 → 该块标黄 |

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
| `OCR_qf` | EXE（WINDOWS） | `app/` + `ui/` + `core` + `engines` + EUI-NEO | GUI 统一入口，`/MD` 对齐 EUI-NEO 静态库 |
| `ocr_qf_cli` | EXE（CONSOLE） | `core` + `engines` + `winhttp` | CLI |
| `ocr_qf_http` | EXE（CONSOLE） | `core` + `engines` + `ws2_32` + `winhttp` | HTTP 服务 |
| `ocr_qf_api` | SHARED | `core` + `engines` + `winhttp` | DLL |
| `ocr_qf_dll_test` | EXE | DLL 验证宿主 | 23 用例 |
| `ocr_qf_bench` | EXE | `core` + `engines` | 分段性能基准 |
| `reading_order_test` | EXE | `core/types.cpp` | 阅读顺序排序（17 用例） |
| `text_fix_test` | EXE | `core/text_fix.cpp` | l/1 检测（11 用例） |
| `tile_dedup_test` | EXE | `det_tile.cpp` | 分块规划/IoU/去重（21 用例） |
| `refine_select_test` | EXE | `core/refine_select.hpp` | 二次识别候选选择/合并（15 用例） |
| `capture_cancel_test` | EXE | `app/screen_capture.cpp` | 截图取消逻辑 |
| `capture_test` / `capture_phys_test` | EXE | 截图管线 | 独立测试 |

> 所有目标均带 `/utf-8`（中文字面量编码）与 `NOMINMAX`（避免 `min/max` 宏冲突）。GUI 目标额外 `/MD`（对齐 EUI-NEO 静态库的 MD_DynamicRelease）。构建方式见 [`USAGE_GUIDE.md`](USAGE_GUIDE.md) §8。