# Onnx 引擎（原生 C++ ONNX Runtime）

> 本文档说明 `onnx` 引擎的设计、依赖、det/rec 管线、配置与性能。
>
> 代码位置：`engines/onnx/ort_engine.{hpp,cpp}`（生命周期 / 管线 / 复核拆分于 `ort_lifecycle.cpp` / `ort_pipeline.cpp` / `ort_refine.cpp`）、`engines/onnx/char_dict.hpp`、`engines/onnx/deps/`、`engines/onnx/runtime/`
> 引擎名：`onnx`（`EngineType::Onnx`，`OnnxEngine::name() == "onnx"`）

---

## 1. 设计定位

`onnx` 是主力 OCR 引擎，使用 `assets/models/PP-OCRv6_tiny` 的 `det.onnx` + `rec.onnx`，**完全用 C++ 在进程内推理**，不依赖任何 Python 子进程。

| 引擎 | 推理方式 | 模型 | 冷启动 | 子进程 |
|---|---|---|---|---|
| `ai` | 远端大模型（LLM） | 远端 LLM | 视网络 | 有 |
| **`onnx`** | **原生 C++ ONNX Runtime（进程内）** | **PP-OCRv6_tiny（det/rec.onnx）** | **约 0.3s** | **无** |

> 历史：tiny（Python 子进程）/ paddle（外部 exe）两条路线已于 2026-12-09 移除，引擎层改为注册表模式（见 `core/ocr_engine.hpp`）。

### 核心设计要点

- **ORT 动态加载**：`LoadLibrary("onnxruntime.dll")` → `OrtGetApiBase` → `GetApi(ORT_API_VERSION)`。彻底绕开本地损坏的 `lib.exe` 工具链，且不静态链接 ORT。
- **CUDA EP 走 vtable**：`SessionOptionsAppendExecutionProvider_CUDA`（`OrtApi` 成员）；**CPU EP 是独立导出函数**（`OrtSessionOptionsAppendExecutionProvider_CPU`，经 `GetProcAddress` 获取）。
- **GPU 可选 + 回退**：仅当 `onnxruntime_providers_cuda.dll` 存在时才注册 CUDA 执行器，缺失时回退 CPU，保证功能始终可用。
- **无 IPC / 无子进程**：`start / recognize / stop` 全部在宿主进程内完成，零进程 fork、零序列化/网络往返。
- **线程安全**：内部 `std::mutex` 保护，`recognize` 调用串行化（引擎非线程安全）。

---

## 2. 依赖

| 依赖 | 位置 | 说明 |
|---|---|---|
| `onnxruntime.dll` | `engines/onnx/runtime/` | ONNX Runtime（ORT C API，约 21 MB） |
| `onnxruntime_providers_shared.dll` | `engines/onnx/runtime/` | ORT provider 共享库 |
| `opencv_world455.dll` | `engines/onnx/runtime/` | OpenCV 4.5.5（图像解码/几何，UE 构建） |
| `opencv_world455.lib` | `engines/onnx/runtime/` | OpenCV 导入库（静态链接，运行期依赖上面的 dll） |
| `onnxruntime_c_api.h` | `engines/onnx/deps/include/` | ORT C API 头 |
| `opencv2/` | `engines/onnx/deps/include/` | OpenCV 头 |
| `pyclipper/clipper.{hpp,cpp}` | `engines/onnx/deps/src/pyclipper/` | unclip 多边形扩张（DB 后处理用） |
| `det_tile.{hpp,cpp}` | `engines/onnx/` | det 分块滑窗纯几何辅助（分块规划 / 多边形 IoU / 跨块去重，见 §3.4） |
| `enhance_crop.hpp` | `engines/onnx/` | 低置信块定向增强预处理纯逻辑（灰度化 + CLAHE，见 §3.5） |
| `refine_select.hpp` | `core/` | 二次识别候选选择与合并纯逻辑（低置信块筛选 / 更可信才替换，见 §3.5） |
| `ctc_decode.hpp` | `core/` | CTC 解码纯逻辑（blank 重置 last_idx / 同列重复步合并 / 置信度均值） |
| `refine_crop.hpp` | `core/` | 二次识别放大裁剪矩形几何（中心扩展 / 越界裁剪） |
| `ort_refine.cpp` | `engines/onnx/` | 低置信块放大重识别编排（`refineBlocks()`，自 `ort_engine.cpp` 拆出）+ 诊断日志转发（`diag::dlog`，见 §3.5） |
| `char_dict.hpp` | `engines/onnx/` | 6906 维 CTC 字符字典（index 1..6904 → `kCharDict`，6905=space） |

> `onnxruntime.dll` 与 `opencv_world455.dll` 需与可执行文件（CLI/HTTP exe 或 DLL）同目录或按探测顺序找到（见 §4 配置）。

---

## 3. det / rec 管线（与 paddlex PP-OCRv6_tiny 对齐）

参数已逐条核对 paddlex 官方源码。

### 3.1 det（DB 检测）

```
图像 (H,W)
  → detResize：limit_side_len=960 / limit_type=max / round-to-32 → (nh, nw)
  → /255 + ImageNet mean/std (HWC→CHW)  → 张量 [1, 3, nh, nw]
  → ORT det.onnx（输入 "x" → 输出 "fetch_name_0" [1,1,nh,nw]）
  → DB 后处理：
       pred > thresh(0.2) 二值化
       → findContours → get_mini_boxes（minAreaRect + 4 顶点）
       → box_score_fast（bbox 内 pred 加权均值 > box_thresh 0.4）
       → unclip（pyclipper，distance = area * 1.4 / length）
       → 坐标按 1/ratio 缩回原图
  → 输出多边形框列表
```

| 超参 | 值 |
|---|---|
| `kLimitSideLen` | 960 |
| `kThresh` | 0.2 |
| `kBoxThresh` | 0.4 |
| `kUnclipRatio` | 1.4 |
| `kMaxCandidates` | 3000 |
| `kMinSize` | 3 |
| mean / std | ImageNet（0.485/0.456/0.406，0.229/0.224/0.225） |

### 3.2 quad crop

```
多边形框 → minAreaRect → 4 顶点（sort by x + reorder）
  → getPerspectiveTransform + warpPerspective（INTER_CUBIC）
  → 若 h/w ≥ 1.5 → rot90（逆时针）
```

> 本 OpenCV 4.5.5（UE 构建）中 `cv::boxPoints` 触发 `_OutputArray::create` 断言，故按 `RotatedRect::points` 公式直接计算 4 顶点，规避该内部调用（`rotatedRectPoints`）。

### 3.3 rec（CTC 识别）

```
crop 图 → resize 到 H=48（保持比例，≤ max_imgW=3200）
  → /255 -0.5 /0.5（HWC→CHW）→ ToBatch（pad 到 maxW）→ 张量 [B, 3, 48, maxW]
  → ORT rec.onnx（输入 "x" → 输出 "fetch_name_0" [B, T, 6906]）
  → CTC decode（纯逻辑已抽至 core/ctc_decode.hpp，可独立单测）：
       每时间步 argmax
       与「上一步 argmax」相同的步合并（is_remove_duplicate）
       blank（列 0）不输出字符，但【重置 last_idx】：a blank a → "aa"
       6906 维 → 字符（1..6904=字典，6905=space）
       置信度 = 选中字符最大概率的均值
  → 每 box 一个 OcrBlock（text / x,y,w,h / confidence）
```

| 超参 | 值 |
|---|---|
| `kRecH` | 48 |
| `kMaxImgW` | 3200 |
| `kDictSize` | 6904（输出维 = 6906 = 6904 + blank + space） |

### 3.4 det 分块滑窗（大图小字增强）

整图检测受 `kLimitSideLen=960` 缩放上限约束：宽或高超过 960px 的图会被等比缩小，**小字被缩糊导致漏检**。分块检测绕开该限制：每块以**原始分辨率**进 det（≤960px 时跳过二次缩放），再跨块去重合并。

```
det.tile_size > 0 且（宽 > 1200px 或 高 > 1200px）时启用
  → det_tile::planTiles(W, H, tile)：按 tile 边长切带重叠（重叠 = tile/4）的网格，行优先
  → 每块 detectOneTile：原分辨率 det.onnx → DB 后处理 → 多边形坐标偏移映射回原图
  → det_tile::dedupByIou(all, 0.3)：跨块去重（贪心 NMS，重叠区同一框保留置信度高者）
  → 合并后的多边形进入后续 crop/rec（与整图路径一致）
  → rec 后文本级去重（dedupByText）：合并「文本相同 + 几何近似」的重复框
    （分块边界切开同一行时 NMS 漏网的重复），保留高置信/长文本者
```

| 超参 | 值 | 说明 |
|---|---|---|
| `det.tile_size`（配置） | `384`（**2026-12-10 起默认开启**，由 512 下调） | 分块边长；`0` = 关闭（整图检测）；范围 64~4096，超范围自动钳制 |
| `kTileMin` | 64 | 分块最小边长 |
| `kTileMax` | 4096 | 分块最大边长 |
| `kTileMinDim` | 1200 | 触发门槛：图宽或高 > 1200px 才分块 |
| `kTileDedupIou` | 0.3 | 跨块去重 IoU 阈值 |
| `kBlockDedupCenterFactor` | 0.8 | 文本级去重几何近似阈值：中心距离 < max(w,h)×0.8 视为同一文字 |

**与阅读顺序排序的配合**：分块切开的两半块水平重叠 IoU 仅 0.14~0.24，去重阈值 0.3 无法合并；`sortInReadingOrder()` 的行重建阶段用"中线接近 + 水平有交集"判定把两半块**合并回整行**（西文补空格、中文直拼、去前导空格防双空格），保证文本不丢、不重复、不双空格。

> 分块只作用于 det 阶段，rec 不变（crop 后本来就到 48px 高）。开启分块后识别耗时增加（块数 × det 推理），小图（≤1200px）不触发。

### 3.5 低置信度二次识别（rec refine）

首次识别逐块得到行级置信度（CTC 选中字符最大概率均值），低置信度块往往是缩略图模糊/字距过密导致识别错误。开启后对这类块**放大重识别**，取更可信的结果替换：

```
rec.refine = 1 时启用
  → selectRefineBlocks：置信度 < rec.refine_threshold 且 crop 边长 ≥ 20px 的块入选
  → 每块以块外接矩形为中心放大 2 倍重新 crop（透视矫正）
  → rec.enhance = 1 时：对 crop 做灰度化（BGR2GRAY）→ CLAHE（clipLimit=2.0，8×8 tile）
      → GRAY2BGR 回 3 通道（enhanceCrop，模型输入形状不变）
  → 全部低置信块合并为一次 rec 批处理（避免逐块调用开销）
  → applyRefineBlocks：仅当二次结果置信度更高才替换文本（几何保留首次值）
```

| 超参 | 值 | 说明 |
|---|---|---|
| `rec.refine`（配置） | `1`（**2026-12-10 起默认开启**） | 低置信度二次识别总开关；仅 onnx 引擎生效 |
| `rec.refine_threshold`（配置） | `0.75` | 触发阈值；范围 0.1~0.99，超范围自动钳制 |
| `rec.enhance`（配置） | `1`（**2026-12-10 起默认开启**） | 低置信块定向增强预处理开关；需配合 `rec.refine=1`；提升模糊/低对比度/光照不均场景准确率 |
| `kRefineMinCropSide` | 20 | 块外接矩形任一边 < 20px 不放大（放大只会引入插值噪声） |
| 放大倍数 | 2.0 | 低置信块 crop 中心扩展 2 倍后重新识别 |
| CLAHE 参数 | clipLimit=2.0，tile 8×8 | `enhanceCrop()`：BGR→灰度→CLAHE→GRAY2BGR（模型输入形状不变） |

**开销控制**：高置信块直通（不重识别）；全部低置信块合并为一次 rec 批处理；每块最多二次识别 1 次（总识别调用 ≤2 次）；二次结果不更可信则保留原结果；二次识别失败静默降级（主结果仍可用）；增强预处理仅作用于已入选的低置信块，不引入额外模型调用。

> 纯逻辑部分（候选选择与合并）在 `core/refine_select.hpp`（`refine_select_test`），放大裁剪矩形几何在 `core/refine_crop.hpp`（`refine_crop_test`），增强预处理在 `engines/onnx/enhance_crop.hpp`（`enhance_crop_test`）；放大重识别编排在 `ort_refine.cpp` 的 `refineBlocks()`（自 `ort_engine.cpp` 拆出）。诊断日志：该文件的 `refineDiagLog` 转发 `app/diag_log.hpp` 的 `diag::dlog`（B5 归一，2026-12-15）——全项目诊断日志收敛为单 writer，开关仍由 `diag.enabled` 控制（`core/diag_switch.hpp`），2MB 轮转。

---

## 4. 配置

`config.ini` 中 `onnx` 引擎相关项：

| 配置项 | 说明 | 默认 |
|---|---|---|
| `engine=Onnx` | 选用 onnx 引擎 | — |
| `paths.onnx_model_dir` | 模型目录，需含 `det/det.onnx` 与 `rec/rec.onnx` | `assets/models/PP-OCRv6_tiny` |
| `paths.onnx_runtime` | `onnxruntime.dll` 路径；**为空时按顺序探测**：`runtime/onnxruntime.dll` → `engines/onnx/runtime/onnxruntime.dll` → `onnxruntime.dll` | 空（自动探测） |
| `det.tile_size` | 分块检测块大小（px）：`0` = 关闭（整图检测）；`384` = 默认（推荐，2026-12-10 起由 512 下调）；范围 64~4096，超范围自动钳制；仅 onnx 引擎生效（见 §3.4） | `384` |
| `rec.refine` | 低置信度二次识别开关：`1` = 开（默认）；仅 onnx 引擎生效（见 §3.5） | `1` |
| `rec.refine_threshold` | 二次识别置信度阈值：低于该值的块触发放大重识别；范围 0.1~0.99，超范围自动钳制 | `0.75` |
| `rec.enhance` | 低置信块定向增强预处理开关：`1` = 开（默认；crop 先灰度化 + CLAHE 再进 rec，提升模糊/低对比度场景准确率）；需配合 `rec.refine=1`，仅 onnx 引擎生效（见 §3.5） | `1` |
| `rec.intra_threads` | ORT 推理线程数：`0` = 自动（默认，引擎按 `min(逻辑核数, 8)` 显式设置——高核机器不再铺满常驻线程拖垮 GUI）；显式值 `1~256` 原样使用；**改后需重启引擎**（会话选项只在 CreateSession 时生效） | `0` |
| `rec.graph_opt` | ORT 图优化等级：`0` = ORT_ALL（基础算子融合/常量折叠）；`1` = ORT_EXTENDED（图分割等高级优化，首次编译开销略增，**2026-12-10 起默认**）；**改后需重启引擎** | `1` |

> 数值配置（`det.tile_size` / `rec.refine_threshold` / `rec.intra_threads` / `rec.graph_opt`）的越界钳制由 `config/app_config.*` 的 `validateConfig()` 集中处理（load/save 两侧共用），单元测试 `validate_config_test`（203 断言，含 `resolveIntraThreads` 归一）；本引擎只消费合法值。

> onnx 直接在进程内加载 `det/rec.onnx`，无子进程开销。

### 命令行 / API 切换

- **CLI**：`ocr_qf_cli.exe --image shot.png --engine onnx --no-translate`
- **HTTP**：`POST /ocr` 请求体 `{"image_base64":"...","engine":"onnx"}`
- **DLL**：`ocr_qf_init` 读 `config.ini` 的 `engine=Onnx`（DLL 无 per-call 引擎参数）

---

## 5. 性能（`ocr_qf_bench.exe` 分段基准）

`bench/bench_main.cpp` 直接调用引擎 `start / recognize / stop` 三段分别计时（CLI/HTTP/DLL 门面每次进程都重载模型，无法分段）。

| 引擎 | 启动模型 start | OCR 识别 ocr | 关闭 stop |
|---|---|---|---|
| **`onnx`** | **约 308ms** | ~150–250ms | 进程内释放（无子进程） |

- **冷启动**：onnx 冷启动约 308ms，无子进程管理开销。
- **OCR 识别本身**：~150–250ms，识别本身不是瓶颈。
- **常驻场景**：onnx 在 HTTP/DLL 常驻下复用引擎，单次识别 ~0.1–0.25s，无重复启动。
- **CPU EP 线程数调优**：ORT 默认 intra-op 线程数 = **逻辑核数**（2026-12-10 口径纠正，原表述「物理核数」有误），且该线程池随 `CreateSession` 创建后进程生命周期常驻——高核机器上 idle 也占满调度配额，表现为 GUI 卡顿。核多（如 32 核）时超线程/频率争抢还反而拖慢——实测 800×640 图，默认（32 线程）ocr ~381ms，设 `rec.intra_threads=4` 降至 ~56ms、`=8` 降至 ~49ms（**约 8 倍提速**）。现「自动」（0）已按 `min(逻辑核数, kAutoIntraThreadsCap=8)` 显式设置，高核机器无需再手动调；≤8 核机器行为不变。
- **图优化等级**：`rec.graph_opt=1`（ORT_EXTENDED）对 PP-OCRv6_tiny 的旧实测为**无收益**（ocr 465→582ms，反而变慢）；该优化对图结构复杂的大模型才可能见效。⚠ 2026-12-10 起默认值已改为 1（用户要求默认开启扩展图优化），上述旧结论**尚未在新默认配置上复测**——若基准显示识别变慢，优先怀疑此项，可临时置 0 对照。

> 具体数值来自 `ocr_qf_bench.exe` 实测（`--runs 3` 取平均/最快）；不同硬件/图片尺寸会有差异。

运行基准：

```bash
./ocr_qf_bench.exe --image shot.png --runs 3
```

---

## 6. 构建与部署

- CMake 目标：`OCR_qf`、`ocr_qf_cli`、`ocr_qf_http`、`ocr_qf_api`、`ocr_qf_bench` 均包含 `OCRQF_ONNX_SOURCES`（`ort_engine.cpp` / `ort_lifecycle.cpp` / `ort_pipeline.cpp` / `ort_refine.cpp` / `det_tile.cpp` / `char_dict.cpp` + `deps/src/pyclipper/clipper.cpp`）。
- 链接：`engines/onnx/runtime/opencv_world455.lib`（静态链接，运行期依赖 `opencv_world455.dll`）。
- 部署：`build/` 需含 `engines/onnx/runtime/onnxruntime.dll` + `opencv_world455.dll`，与 exe/DLL 同目录（或按 `onnx_runtime` 探测）。2026-12-09 起 CMake 会在 configure 阶段自动探测 `engines/onnx/runtime/` 下的运行时 dll 并通过 POST_BUILD 拷到各产物目录（exe/dll 旁），无需手动拷贝；dll 缺失的环境（如 CI）自动跳过部署，且依赖 OpenCV 的测试（session_json / enhance_crop）不注册进 ctest。
- 构建命令：

```bash
cd build
MSYS2_ARG_CONV_EXCL="*" cmake -G Ninja -DCMAKE_CXX_FLAGS="/MD /EHsc" ..
ninja OCR_qf ocr_qf_cli ocr_qf_http ocr_qf_api ocr_qf_bench
```

---

## 7. 验证（已通过）

| 用例 | 预期 | 结果 |
|---|---|---|
| 引擎端到端（CLI） | ai/onnx 均识别成功 | ✅ |
| onnx 冷启动 | ~308ms | ✅ |
| onnx OCR 识别 | 识别块 + 置信度，文本准确 | ✅ |
| onnx GPU 回退 | 无 CUDA dll → 自动回退 CPU，识别正常 | ✅ |
| onnx 常驻（HTTP/DLL） | 引擎复用，单次识别 ~0.1–0.25s | ✅ |
| onnx 无 Python 依赖 | 不依赖 `runtime/python/`，进程内推理 | ✅ |
| `ocr_qf_bench` 分段计时 | start/ocr/stop 三段独立输出 | ✅ |
| `tile_dedup_test` 单元测试 | 分块规划 / 多边形 IoU / 跨块去重全部 PASS | ✅ |
| 分块端到端（1400×900 图，`det.tile_size=512`） | 5 行正确合并、单空格、阅读顺序正确 | ✅ |
| `refine_select_test` 单元测试 | 候选选择 / 阈值边界 / 尺寸筛选 / 更可信才替换全部 PASS | ✅ |
| 二次识别端到端（低置信图，`rec.refine=1`） | 低置信块触发放大重识别，二次结果更差时保留原结果，高置信块直通零开销 | ✅ |
| `block_dedup_test` 单元测试 | 空白归一化 / 几何近似判定 / 合并策略（高置信/长文本保留）全部 PASS | ✅ |
| 增强预处理端到端（低对比度图，`rec.enhance=1`） | `oCR_qf enhance test line` 误识块由「不替换」变为「更可信替换」，`[enhance=on]` 日志标记正常 | ✅ |
| `validate_config_test` 单元测试 | 数值配置钳制（越界收敛 / 非法回落 / 落盘兜底）203 断言全部 PASS | ✅ |
