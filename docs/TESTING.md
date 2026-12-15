# OCR_qf 测试文档

> 本文档列出 OCR_qf 的全部**单元测试与验证工具**：覆盖范围、构建与运行方式、判定标准、CI 自动化。
> 面向：开发者修改代码后做回归验证。
>
> 相关文档：[`ARCHITECTURE.md`](ARCHITECTURE.md)（模块与数据流）、[`API_REFERENCE.md`](API_REFERENCE.md)（接口契约）、[`USAGE_GUIDE.md`](USAGE_GUIDE.md)（使用指南）。

---

## 1. 测试总览

> **CTest 注册情况**：下表中标注「无（纯逻辑）」/「无（纯几何）」/「无（Win32）」/「无头抓屏」的 **18 项**无条件注册进 CTest；`session_json_test` / `enhance_crop_test` 两项依赖 OpenCV 运行库，**仅在 configure 时检测到 `engines/onnx/runtime/` 下的运行时 dll 才注册**（缺失则跳过，见 §3.1 首次克隆提示）；`capture_cancel_test` / `ocr_qf_dll_test` / `ocr_qf_bench` 依赖真实输入或引擎运行时，**不注册 CTest**，需手动运行（原因见 §4）。故本地 dll 齐全时 `ctest` 共跑 **20 项**，CI（无 dll）跑 18 项。

| 测试目标 | 源文件 | 依赖 | 用例数 | 覆盖内容 |
|---|---|---|---|---|
| `reading_order_test` | `tests/unit/reading_order_test.cpp` | 无（纯逻辑） | 19 断言 | `OcrResult::sortInReadingOrder` / `fullText` / 段落聚合 / 跨块行合并 / 幂等性 |
| `text_fix_test` | `tests/unit/text_fix_test.cpp` | 无（纯逻辑） | 11 断言 | `looksLikeOneForEll`（l/1 混淆检测：触发/不触发边界） |
| `tile_dedup_test` | `tests/unit/tile_dedup_test.cpp` | 无（纯几何） | 21 断言 | `det_tile::planTiles` / `polyIoU` / `dedupByIou`（分块规划、多边形 IoU、跨块去重） |
| `refine_select_test` | `tests/unit/refine_select_test.cpp` | 无（纯逻辑） | 15 断言 | `selectRefineBlocks` / `applyRefineBlocks`（二次识别候选选择、阈值/尺寸筛选、更可信才替换） |
| `block_dedup_test` | `tests/unit/block_dedup_test.cpp` | 无（纯逻辑） | 28 断言 | `normalizeBlockText` / `blocksGeomNear` / `dedupByText`（分块后文本级重复框去重：空白归一化、几何近似判定、高置信/长文本保留、空文本不参与） |
| `validate_config_test` | `tests/unit/validate_config_test.cpp` | 无（纯逻辑） | 203 断言 | `validateConfig` / `clampTileSize` / `clampRefineThreshold` / `clampIntraThreads` / `resolveIntraThreads` / `clampGraphOpt` / `clampFontSize` / `clampToastDuration` / `clampToastFontSize` / `validHttpPort` / `clampCaptureTimeout` / `readIniBoolEarlyDefault` / `readIniStringEarly` / `clampAiRefineMaxBlocks`（配置钳制：越界收敛、非法文本回落、NaN 防护、loadConfig 越界回落、saveConfig 落盘前兜底与 round-trip 一致性；2026-12-09 抓屏超时钳制 17 例；2026-12-10 新增默认值调整 8 例、`no_window`/`follow_ui` 默认与早期读取 12 例、`resolveIntraThreads` 归一 6 例、`ai.provider` 废弃静默忽略与 `online_api_model` 13 例、低置信块 AI 复核三键 22 例） |
| `ctc_decode_test` | `tests/unit/ctc_decode_test.cpp` | 无（纯逻辑） | 18 断言 | `ctcDecodeProbs`（CTC 解码：空输入、全 blank、相邻重复合并、blank 断开、置信度均值、长序列、连续重复字符 888/777777 场景） |
| `refine_crop_test` | `tests/unit/refine_crop_test.cpp` | 无（纯几何） | 11 断言 | `refineCropRect`（二次识别放大裁剪矩形：中心扩展、越界裁剪、超小块跳过、scale=1 与原外接矩形一致） |
| `settings_input_test` | `tests/unit/settings_input_test.cpp` | 无（纯逻辑） | 24 断言 | `applyClampedInput`（设置页数值输入：解析失败不改动字段、越界钳制、NaN 防护、round-trip 落盘一致性） |
| `instance_control_test` | `tests/unit/instance_control_test.cpp` | 无（Win32） | 19 断言 | 单实例控制判定路径（无互斥体/交信号接管/枚举活窗口、交信号事件置位复位与跨句柄存活） |
| `status_layout_test` | `tests/unit/status_layout_test.cpp` | 无（纯逻辑） | 32 断言 | `statusFontSize`（跟随全局字号无上限钳制）/ `scrollHeightFor`（字号变大滚动区单调变小）/ `estimateTextWidth` / `truncateToWidth`（状态行布局纯函数） |
| `settings_nav_tier_test` | `tests/unit/settings_nav_tier_test.cpp` | `app/ui/settings_nav_tier.hpp` | 21 断言 | `settingsNavTier` 三档边界（1000/760）/ 标签宽钳制 / 图标开关 / 行数 460 断点 / 脚注位置（设置标签带纯函数） |
| `ui_state_defaults_test` | `tests/unit/ui_state_defaults_test.cpp` | `app/ui/ui_state.hpp`（header-only） | 9 断言 | `AppState` / `RenderState` 折叠默认值守护（配置卡与性能指标默认折叠；预览 / AI 快捷配置 / 原文译文区默认展开；RenderState 快照默认与 AppState 一致，2026-12-13 mockup P1 ③） |
| `cli_utils_test` | `tests/unit/cli_utils_test.cpp` | 无（纯逻辑） | 20 断言 | `cli::jsonStr` / `jsonEscape`（JSON 转义，P2-6） |
| `http_util_test` | `tests/unit/http_util_test.cpp` | 无（纯逻辑） | 115 断言 | `http::base64Decode` / `base64LooksMalformed` / `parseBody` / `findHeaderLineStart` / `contentLength` 三态 / `headerValue` / `queryParam` / `tokenOk` / `parseRequest` / `jsonError` / `httpResponse`（HTTP 纯函数工具集，T2：含 P0-2/P0-3/S1 回归、S2 base64 阈值、C3 JSON 字面量校验） |
| `compat_layer_test` | `tests/unit/compat_layer_test.cpp` | 无（纯逻辑） | 74 断言 | `compat::stripDataUriPrefix` / `extractOpenAiImageBase64` / `extractOpenAiModel` / `toUmiJson` / `sessionToUmiJson` / `toOpenAiJson` / `toOpenAiErrorJson` / `makeChatCmplId`（Umi-OCR / OpenAI 对外契约：字段名、类型、状态码、ms→秒换算） |
| `json_extract_test` | `tests/unit/json_extract_test.cpp` | 无（纯逻辑） | 52 断言 | `jsonExtractString` / `jsonExtractNumber` / `jsonExtractArray` / `jsonParseBlocks`（引擎 JSON 字段提取，M1 收敛：转义还原、`\uXXXX`、引号数字、嵌套数组、块解析与 box 外接矩形修复） |
| `session_json_test` | `tests/unit/session_json_test.cpp` | OpenCV | 44 断言 | `session` JSON 序列化字段与 `has_confidence` 语义（P2-6）；引擎名表项数与枚举项数一致性（D1 回归，用例 6） |
| `enhance_crop_test` | `tests/unit/enhance_crop_test.cpp` | OpenCV | 8 断言 | `enhanceCrop`（低置信块定向增强：尺寸/通道保持、均匀图近似恒等、低对比度放大、确定性） |
| `screen_grab_test` | `tests/unit/screen_grab_test.cpp` | 无头抓屏（Win32 user32/gdi32） | 58 断言 | `clampRect`（矩形钳制 14 例）/ `regionToBmp`（BMP 编码像素级校验 26 例）/ `findWindowRect`（窗口匹配 3 例）/ `grabFullScreen`（整屏抓取 3 例）/ `grabScreenRegion`（端到端 12 例）；实机用例只断言 `ok`+尺寸，不断言像素内容（CI runner 虚拟显卡可能抓空白桌面） |
| `capture_cancel_test` | `tests/interactive/capture_cancel_test.cpp` | Win32（user32/gdi32） | 2 场景 | 截图覆盖窗取消逻辑（拖拽中 Esc / 松开后右键） |
| `ocr_qf_dll_test` | `dll/test_dll.cpp` | DLL 运行时 + 测试图 | 40 用例 | DLL 全流程（init/OCR/翻译/抓屏/错误码/热缓存/异常数据）；真实 OCR 用例需 `capture_phys_out.bmp`（见 §2.5） |
| `ocr_qf_bench` | `bench/bench_main.cpp` | 引擎运行时 | — | 分段性能基准（start/recognize/stop 三段计时） |

> **验证工具**：`tools/make_lowcontrast_img.cpp`（构建目标 `make_lowcontrast_img`）生成低对比度测试图（灰字浅底 + 高斯模糊 + 噪声），供 `rec.enhance`（低置信块增强预处理）开/关端到端对比，非单元测试。

> **编码约定**：所有测试目标的断言期望值用**显式 ASCII/数字字节**构造（`S()` 辅助），断言标签用英文，避免 MSVC 源文件编码（GBK/UTF-8）差异干扰。所有测试目标必须带 `/utf-8` 编译选项（见 `CMakeLists.txt`）。

---

## 2. 各测试说明

### 2.1 reading_order_test（阅读顺序排序）

验证 `core/types.hpp` 中 `OcrResult::sortInReadingOrder()` 与 `fullText()` 的拼接规则：

1. 乱序检测框 → 重排后按「行聚类 → 行内 x → 行按 y」正确排序；
2. 同段相邻两行（中线距 ≤ 0.75×行高且水平重叠）→ `fullText` 直拼（不换行）；
3. 段落间距大 → `fullText` 换行；
4. 同行相邻块：中文小间距直拼；西文（含字母数字）补空格；
5. 排序幂等性（重复调用结果不变）；
6. 跨块行合并：分块检测切开的两半块（中线接近 + 水平有交集）合并为单块，不产生双空格、不丢文本。

### 2.2 text_fix_test（l/1 混淆检测）

验证 `core/text_fix.hpp` 的 `looksLikeOneForEll()`：

1. 字母间 `1`（`fu1Text`、`reco1gnize`）→ 标记疑似混淆（true）；
2. 独立数字 / 版本号（`v1.0`）/ 中文语境的 `1`（`共 1 个`）→ 不触发（false）；
3. 首尾 `1`（无相邻字母）→ 不触发（false）。

### 2.3 tile_dedup_test（分块滑窗几何）

验证 `engines/onnx/det_tile.hpp` 的三个纯几何函数：

1. `planTiles(W, H, tile)`：按 tile 边长规划带重叠（tile/4）的分块网格，行优先顺序，块不越界；
2. `polyIoU(a, b)`：两点数多边形交并比（Sutherland-Hodgman 裁剪），退化多边形返回 0；
3. `dedupByIou(polys, 0.3)`：贪心 NMS——重叠区同一框被两块检出时保留置信度高者，阈值边界行为正确。

### 2.3b refine_select_test（二次识别候选选择与合并）

验证 `core/refine_select.hpp` 的两个纯逻辑函数：

1. `selectRefineBlocks(res, params)`：开关关闭 → 空；低置信（`confidence < threshold`）且 crop 边长 ≥ 20px 的块入选，高置信块与过小 crop 跳过，阈值等于时不选（`>=` 跳过），返回下标升序；
2. `applyRefineBlocks(res, idx, texts, confs)`：仅当二次结果置信度**更高**才替换文本与置信度（更差保留原值）；几何（x/y/w/h）始终保留首次值；结果数组缺失/下标越界不替换（防越界）。

### 2.3c block_dedup_test（文本级重复框去重）

验证 `core/block_dedup.hpp` 的三个纯逻辑函数：

1. `normalizeBlockText(s)`：去首尾空白、连续空白合并为单空格（分块边界 rec 输出的尾随空格不影响"相同文本"判定）；
2. `blocksGeomNear(a, b, 0.8)`：两框中心点距离 < max(w,h)×0.8 视为几何近似；临界值（= 阈值）不近似；空框（w/h ≤ 0）不参与比较；
3. `dedupByText(blocks, 0.8)`：文本相同 + 几何近似才合并；保留策略为置信度高者 → 文本更长者 → 先出现者；空文本块不参与去重；返回下标按原顺序升序；输入为空返回空。

### 2.3d 低置信块增强端到端（rec.enhance）

`rec.enhance` 的增强逻辑已抽为 `engines/onnx/enhance_crop.hpp` 的 `enhanceCrop()`，有独立单元测试 `enhance_crop_test`（8 断言：尺寸/通道保持、均匀图近似恒等、低对比度放大、确定性）。另走 CLI 端到端对比验证真实识别效果：

1. 用 `make_lowcontrast_img.exe` 生成低对比度测试图（如 `lowcontrast_hard.png`，灰字浅底 + 噪声）；
2. `rec.refine=1` + 阈值调高（如 0.99）强制触发全部低置信块二次识别；
3. 对比 `rec.enhance=0/1` 的 CLI 输出与 `OCR_qf_diagnose.log`：开启后 `[enhance=on]` 标记出现，误识块由「不替换」变为「更可信替换」。

### 2.3e validate_config_test（配置校验集中化）

验证 `config/app_config.*` 的钳制逻辑（步骤 G）：

1. `clampTileSize` / `clampRefineThreshold` / `clampIntraThreads` / `clampGraphOpt`：合法值原样通过；越界值收敛到边界（如 99999→4096、2.5→0.99、9999→256、2→0）；0 的语义值（关闭/自动）保留；
2. `resolveIntraThreads`：正数原样返回（显式配置不受上限覆盖）；0（自动）归一到 `[1, min(逻辑核数, kAutoIntraThreadsCap=8)]`；负值按自动处理；多次调用幂等；
3. `validateConfig`：整体校验把全部数值字段收敛到合法域，且幂等；
4. `loadConfig` 越界回落：写入越界 config.ini 后读取，数值被钳制（tile=4096、thr=0.99、threads=0）；非法文本（`abc`/`xyz`）回落默认值；`1e99` 等超 int 范围值经 `stoi` 抛 `out_of_range` 回落 0；
5. `saveConfig` 落盘兜底：传入越界 `AppConfig`，落盘文件中的值已被 `validateConfig` 钳制，重新 load 后与钳制后期望一致（round-trip 一致性），保证 config.ini 永远合法；
6. 默认值与早期读取（2026-12-09/10 累计）：8 个调整过的默认值（`translate.enabled` / `ui.auto_copy` / `det.tile_size` / `rec.refine` / `rec.enhance` / `rec.graph_opt` / `external.http.no_window` / `external.http.follow_ui`）在旧配置缺键时保持新默认、显式写旧值时用户选择优先；`readIniBoolEarlyDefault` / `readIniStringEarly` 键缺失返回调用方默认值；
7. **废弃键与新增键（2026-12-10，case22，13 例）**：`ai.provider` 已删除（`AiProvider` 枚举移除，5 家服务商全走 OpenAI 兼容接口、该键无消费点）——旧配置残留行**静默忽略且不让整份配置加载失败**，5 个历史值（`OpenAiCompatible`/`Doubao`/`Kimi`/`Zhipu`/`Ollama`）逐一验证被忽略、其余键照常解析；`saveConfig` **不再落盘** `ai.provider`（用新增的 `readAll()` 读回整个文件做「含/不含某键」断言），且 `ai.model` 等无关键未受牵连；新增 `translate.online_api_model`（翻译 OnlineApi 后端此前借用 `ai.model`，现独立成键）验证解析含 trim、缺键保持空串（翻译层据此回落旧行为）、落盘与 round-trip 一致、空串也可持久化。
8. **低置信块 AI 复核三键（2026-12-10，case23，22 例）**：`ai.refine_enabled` / `ai.refine_threshold` / `ai.refine_max_blocks` 默认值（关 / 0.9 / 5——阈值 2026-12-10 实测后从 0.5 调到 0.9：onnx 对糊图「自信地错」，字符级错误的块置信度仍 >0.88，0.5 零触发）、旧配置缺键保持默认、正常解析、阈值越界钳制（1.5→0.99、-1→0.1，复用 `clampRefineThreshold`）、阈值非法文本回落 0.9、块数上限钳制（100→20、0/-3→默认 5）、块数非法文本回落 5、`clampAiRefineMaxBlocks` 纯函数直测、saveConfig 落盘三键与 round-trip、开关关也落盘。

### 2.3f screen_grab_test（无头抓屏，2026-12-09 新增）

验证 `core/screen_grab/screen_grab.cpp` 的五个函数（58 断言，分五组）：

1. **`clampRect`（14 例）**：矩形钳制到屏幕内——完全在内原样返回；负坐标/右下越界/四边同时越界钳制；完全在外（左/右/下）返回 false；零宽/零高/负宽返回 false；屏幕尺寸为零返回 false；单像素/贴边/越界一像素等边界；
2. **`regionToBmp`（26 例）**：BMP 编码像素级校验——BMP 头字段（`BM` 魔数 / `bfSize` / `bfOffData=54` / `biSize=40` / `biWidth` / `biHeight` 为负 / `biBitCount=24` / `biCompression=0`）；行 4 字节对齐（5px 宽 → 16 字节/行）；裁剪区域像素与合成图案（R=x%256, G=y%256, B=(x+y)%256）逐像素比对；越界裁剪自动钳制；完全越界/零宽高/空指针/非法尺寸返回空；单像素裁剪；
3. **`findWindowRect`（3 例）**：不存在标题返回 false；空标题返回 false；自身进程窗口被跳过（selfPid 过滤）；
4. **`grabFullScreen`（3 例）**：整屏抓取尺寸与 `GetSystemMetrics` 一致、DIB 大小 = w×h×3、重复调用结果一致（无状态泄漏）；无桌面会话时打印 SKIP 不计失败；
5. **`grabScreenRegion`（12 例）**：端到端三种 source——Full（尺寸=屏幕、BMP 有效、error_code=kOk）/ Rect（合法区域尺寸匹配、越界钳制、完全越界与零宽返回 kBadRect）/ Window（标题不存在与空标题返回 kTargetNotFound）/ Monitor（未实现返回 kTargetNotFound，不静默回落主屏）；连续 20 次调用全部成功（无状态累积 / GDI 不泄漏）。

> **实机用例只断言 `ok` + 尺寸，不断言像素内容**：CI runner 的虚拟显卡可能抓到空白桌面，断言像素会产生假失败。纯函数部分（clampRect / regionToBmp）任意机器可跑，实机部分（findWindowRect / grabFullScreen / grabScreenRegion）在无桌面会话环境下打印 SKIP 不计失败，故可安全注册进 ctest。
>
> **注（2026-12-15）**：`regionToBmp` 新增第 7 参 `dibStride`（0 = 默认 `dibW*3`，向后兼容）——GetDIBits 产出的 DIB 行按 4 字节对齐，`app/screen_capture.cpp` 按 `rh*paddedRow` 分配 DIB 并传 `paddedRow=(rw*3+3)&~3`，修复 24bit 行对齐溢出闪退。既有 26 例走默认路径，未断言该参数。

### 2.3g compat_layer_test（外部客户端兼容层契约）

验证 `http/compat_layer.cpp` 的对外契约（74 断言，2026-12-09 方案 3「标准化」）：

1. `stripDataUriPrefix` / `extractOpenAiImageBase64`：data URI 剥前缀、裸 base64 原样返回；标准 vision 对象 / 简化字符串 / content 纯字符串兜底 / 多图取最后 / 无图；
2. `extractOpenAiModel`：有 model 取之、缺省回落；
3. `toUmiJson` / `sessionToUmiJson`：text / dict 两形态、各状态码、成功 / 无文本 / 引擎失败、ms→s 换算；
4. `toOpenAiJson` / `toOpenAiErrorJson`：字段齐全性与类型、usage 估算、中文折算、error 对象结构；
5. `makeChatCmplId`：前缀 / 唯一性。

第三方客户端（StarPie 等）按文档字段直连，字段名或类型一变即破坏兼容——契约测试把字段钉死防回归。零外部依赖（不链接引擎 / OpenCV / Winsock），任意机器可跑。

### 2.3h ui_state_defaults_test（折叠默认值守护）

守护 `app/ui/ui_state.hpp` 的 `AppState` / `RenderState` 默认值（9 断言，2026-12-13 mockup P1 ③ commit C）：配置卡与性能指标详细默认折叠（首屏留给结果卡，卡头状态条常显）；预览 / AI 快捷配置 / 原文译文区默认展开；`RenderState` 快照字段默认值与 `AppState` 一致。纯结构体默认值断言，header-only 无依赖，任意机器可跑。

### 2.4 capture_cancel_test（截图取消逻辑）

用 `PostMessage` 注入合成事件验证 `app/screen_capture.cpp` 的两种取消场景：

1. **拖拽中按 Esc**：按下 → 移动（进入框选）→ 按 Esc → `captureScreenRegion` 返回空（不识别）；
2. **松开后按右键**：完成选区 → 右键取消 → 返回空。

判定标准：返回 `vector` 的 `size()==0` 即代表"无选区、不识别"。

### 2.5 ocr_qf_dll_test（DLL 验证宿主）

`ocr_qf_dll_test.exe` 覆盖 DLL 全部导出函数与错误路径（40 用例，接口与验证表见 [`USAGE_GUIDE.md`](USAGE_GUIDE.md) §7）：

- 未 init 调用返回 2、`last_error` 非空；空数据/空缓冲区/空文本返回 2；不存在文件返回 7；
- 真实 PNG OCR（onnx）返回 0，3 块；
- 第二次 OCR（引擎热缓存）0.06s；
- 损坏 BMP（头声明大小 ≠ 实际）返回 5，宿主不崩溃；
- `shutdown` 后调用返回 2，可重新 `init`；
- **抓屏导出（2026-12-09 新增，14 例）**：`ocr_qf_capture` / `ocr_qf_capture_ocr` 的 GetProcAddress 校验（1）；`ocr_qf_capture` 无需 init 即可调用——NULL req / 空缓冲区 / 未知 source 返回 2，窗口不存在 / monitor 未实现 / 矩形越界返回 8，局部矩形抓屏成功返回合法 BMP（7）；`ocr_qf_capture_ocr` 未 init 返回 2、init 后抓屏识别返回 0 或 5、结果 `input` 标注 `capture:`、窗口不存在返回 8（4）；
- Python ctypes 全流程正常。

> **运行前置**：真实 OCR 用例依赖 build 目录下的 `capture_phys_out.bmp`（由 `capture_phys_test` 真实点击屏幕生成的截图）。该文件缺失时这组用例会以「无法读取图片文件」（退出码 7）失败——属环境缺失而非功能缺陷，重新运行 `capture_phys_test` 生成即可。

### 2.6 ocr_qf_bench（分段性能基准）

`bench/bench_main.cpp` 直接调用引擎 `start / recognize / stop` 三段分别计时：

```bash
./ocr_qf_bench.exe --image shot.png --runs 3
```

用于对比引擎冷启动（onnx ~308ms），数值见 [`engines/onnx/README.md`](../engines/onnx/README.md) §5。

---

## 3. 构建与运行

### 3.1 构建（需先导出 MSVC/SDK 环境变量，见 [`USAGE_GUIDE.md`](USAGE_GUIDE.md) §8.2）

> **⚠️ 首次克隆必读（运行时 dll）**：`session_json_test` / `enhance_crop_test` 静态链接 `opencv_world455.lib`，启动即需 `opencv_world455.dll` 等运行时库，而 `engines/onnx/runtime/*.dll` 被 `.gitignore` 忽略**不入库**。首次克隆后这些 dll 缺失，configure 会跳过这两个测试的 ctest 注册（只跑 18 个而非 20 个），且构建产物目录不会自动部署 dll。请先从内部渠道获取 `opencv_world455.dll`、`onnxruntime.dll`、`onnxruntime_providers_shared.dll` 三个文件放入 `engines/onnx/runtime/`，再执行 configure——configure 会探测到它们并自动注册这两个测试、自动把 dll 部署到各产物目录。CI 环境无 dll，正是按「跳过这两个测试」的路径跑的。

```bash
cd build
MSYS2_ARG_CONV_EXCL="*" cmake -G Ninja -DCMAKE_CXX_FLAGS="/MD /EHsc" ..
# 一次编译全部 20 个单元测试（聚合目标，CI 用同一目标）
ninja tests
# 截图类与 DLL 宿主测试不在聚合目标内，按需单独构建
ninja capture_cancel_test ocr_qf_dll_test
```

> **`tests` 聚合目标**（`CMakeLists.txt` 的 `add_custom_target(tests DEPENDS ...)`）：一次编译 `OCRQF_TEST_TARGETS` 列出的 20 个测试可执行文件，避免重复罗列 `-t` 参数。与 `ctest` 的分工——**目标只负责编译，ctest 负责运行**。不含 `capture_*`（依赖真实鼠标输入）与 `ocr_qf_dll_test`（需引擎运行时 + 测试图）。`screen_grab_test`（无头抓屏）已纳入聚合目标。
>
> **交互测试链接（2026-12-15 修复）**：`ocr_qf_add_interactive_test` 助手已链 `ocr_qf_screen_grab`——`app/screen_capture.cpp` 调用 `grab::regionToBmp` / `grab::grabFullScreen`（core/screen_grab），此前缺链导致三个交互测试（capture / capture_cancel / capture_phys）全量构建 LNK2019。新交互测试无需另加链接。
>
> **无 EUI-NEO SDK 的环境**：configure 时加 `-DOCRQF_BUILD_GUI=OFF` 跳过 GUI 目标与 SDK 查找，测试照常构建运行（CI 就是这么跑的）。

> **CMake 4.4 + Git Bash 注意**：`vs_link_exe --rc=rc` 在 Git Bash 下找不到 `rc.exe`（cmd 子进程 PATH 问题），`build/CMakeFiles/rules.ninja` 中的 rc 路径已改为完整路径；若重新 configure 需再改一次。详见 [`DEVELOPMENT.md`](DEVELOPMENT.md) §2。

### 3.2 运行

**一键全跑（CTest）**：

```bash
cd build
ctest --output-on-failure          # 本地 dll 齐全：期望 20/20；CI（无 dll）：18/18，耗时 < 1s
```

**逐个运行**：

```bash
cd build
./reading_order_test.exe   # 期望：=== 0 failure(s) ===，退出码 0
./text_fix_test.exe        # 期望：全部 PASS，退出码 0
./tile_dedup_test.exe      # 期望：全部 PASS，退出码 0
./refine_select_test.exe   # 期望：ALL PASS，退出码 0
./block_dedup_test.exe     # 期望：ALL PASS，退出码 0
./cli_utils_test.exe       # 期望：ALL PASS，退出码 0
./http_util_test.exe       # 期望：ALL PASS，退出码 0
./json_extract_test.exe    # 期望：ALL PASS，退出码 0
./session_json_test.exe    # 期望：ALL PASS，退出码 0
./validate_config_test.exe # 期望：ALL PASS，退出码 0
./ctc_decode_test.exe      # 期望：ALL PASS，退出码 0
./refine_crop_test.exe     # 期望：ALL PASS，退出码 0
./enhance_crop_test.exe    # 期望：ALL PASS，退出码 0
./settings_input_test.exe   # 期望：全部断言通过，退出码 0
./instance_control_test.exe # 期望：全部断言通过，退出码 0
./status_layout_test.exe    # 期望：全部断言通过，退出码 0
./settings_nav_tier_test.exe # 期望：全部断言通过，退出码 0
./ui_state_defaults_test.exe # 期望：全部断言通过，退出码 0
./compat_layer_test.exe     # 期望：74/74 通过，退出码 0
./screen_grab_test.exe     # 期望：58/58 PASS（无头抓屏，实机用例无桌面会话时 SKIP 不计失败），退出码 0
./capture_cancel_test.exe  # 期望：2 场景均 PASS，退出码 0
./ocr_qf_dll_test.exe      # 期望：40/40 PASS（需 capture_phys_out.bmp，见 §2.5）
```

**判定标准**：所有测试以退出码为准——全部断言通过返回 `0`，任一失败返回 `1`（`capture_cancel_test` 同）。可在 CI / 脚本中用 `if ($LASTEXITCODE -ne 0)` 或 shell `&&` 串联。

### 3.3 CI（GitHub Actions）

`.github/workflows/ci.yml`，触发条件为 push / PR 到 `main` 与手动 `workflow_dispatch`：

| 步骤 | 命令 | 说明 |
|---|---|---|
| 环境 | `ilammy/msvc-dev-cmd@v1`（arch x64） | `windows-latest` 自带 MSVC + Windows SDK |
| 配置 | `cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DOCRQF_BUILD_GUI=OFF` | 跳过 GUI 目标与 EUI-NEO 依赖 |
| 编译 | `cmake --build build --config Release --target tests` | 20 个测试目标 |
| 运行 | `ctest --output-on-failure -C Release` | 任一失败即 job 失败 |
| 警告检查 | 干净全量编译后 `grep -aE "warning C[0-9]+"`（排除 `clipper.cpp`） | **自有代码警告数 > 0 即失败** |

**覆盖范围与已知缺口**：

- ✅ 覆盖：18 个纯逻辑 / 低依赖测试目标（CI 无运行时 dll，故 `session_json` / `enhance_crop` 两个 OpenCV 测试不注册；本地 dll 齐全时为 20 个），以及全量 `/W4` 警告门禁。
- ❌ **不覆盖 GUI 目标 `OCR_qf`**：它依赖 EUI-NEO 二进制 SDK（约 28MB，仓库外、无公开下载地址），GitHub runner 上无法获取。故 `app/` 下（`main.cpp` / `ui_*.cpp` / `screen_capture.cpp` / `tray.cpp` / `launcher.cpp`）的编译错误 CI 抓不到，**须靠本地构建发现**；GUI 行为变更须手动冒烟（§3.4）。
- ❌ 不覆盖 `capture_*`（依赖真实鼠标输入与桌面会话）与 `ocr_qf_dll_test` / `ocr_qf_bench`（需引擎运行时与测试图），须手动运行（见 §3.2 逐个运行清单）。
- 核心逻辑（约 21k 行中的绝大部分）已被完整覆盖，日常改动的回归风险主要由 CI 承担。

### 3.4 回归建议

- 改动 `core/types.hpp`（排序/拼接/分段）→ 跑 `reading_order_test`；
- 改动 `core/text_fix.*` → 跑 `text_fix_test`；
- 改动 `engines/onnx/det_tile.*` 或分块逻辑 → 跑 `tile_dedup_test`；
- 改动 `core/refine_select.hpp` 或 `ort_refine.cpp` 的 `refineBlocks` / `enhanceCrop` → 跑 `refine_select_test`；`rec.enhance` 增强路径另做端到端对比（见 §2.3d，用 `make_lowcontrast_img` 生成的低对比度图）；
- 改动 `core/block_dedup.hpp` 或 `ort_engine.cpp` 的 `dedupByText` 接入 → 跑 `block_dedup_test`；
- 改动 `core/ctc_decode.hpp` 或 `ort_engine.cpp` 的 `ctcDecode` 转发 → 跑 `ctc_decode_test`；
- 改动 `core/refine_crop.hpp` 或 `ort_refine.cpp` 的 `refineBlocks` 裁剪循环 → 跑 `refine_crop_test`；
- 改动 `engines/onnx/enhance_crop.hpp` → 跑 `enhance_crop_test`；
- 改动 `config/app_config.*` 或设置页数值输入钳制 → 跑 `validate_config_test`；
- 改动 `core/screen_grab/*`（无头抓屏）→ 跑 `screen_grab_test`；
- 改动 `app/screen_capture.cpp` → 跑 `capture_cancel_test`；
- 改动 `dll/` → 跑 `ocr_qf_dll_test`；
- 改动 GUI 页面 → 手动冒烟（启动 `OCR_qf.exe`，截图识别 + 检查警示横幅/分段渲染）。

---

## 4. 已知限制

- `capture_cancel_test` 依赖真实屏幕与合成事件注入，需在**有桌面会话**的环境下运行（无显示器会话中覆盖窗无法创建）。
- `ocr_qf_dll_test` 与 `ocr_qf_bench` 需要引擎运行时（onnx 模型）；`ocr_qf_dll_test` 的真实 OCR 用例还需 `capture_phys_out.bmp` 测试图（见 §2.5）。§1 表格中的纯逻辑项（含 `screen_grab_test` 的纯函数部分）无此依赖，可在任意环境运行（CI 即如此）；`screen_grab_test` 的实机用例（findWindowRect / grabFullScreen / grabScreenRegion）在无桌面会话环境下打印 SKIP 不计失败。
- 金样例回归（固定截图 + 期望输出 JSON 的端到端比对）尚未实现，是后续改进方向。
- CI 无法覆盖 GUI 目标（私有 SDK 拿不到），`app/` 下的编译错误与 GUI 行为回归须靠本地构建 + 手动冒烟，这是当前自动化测试的最大缺口。
