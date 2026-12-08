# 重构计划：识别页结构拆分 + onnx 引擎纯逻辑抽取（P1 + P2）

> 日期：2026-12-08 · 范围：`app/ui/ui_recognize_page.cpp`、`engines/onnx/ort_engine.cpp`
> **状态：已执行完毕**——P1 提交 `9031e57`，P2 提交 `ecf31bb`，32 个新断言全绿，未推送。
> 原则：**行为零变化**——两步重构都只做「移动/拆分」，不改任何渲染语义与识别逻辑；每步编译 + 手动回归 + 独立提交，随时可单独回滚。

---

## 一、背景与动机

| 编号 | 对象 | 问题 | 已发生的实际损失 |
|---|---|---|---|
| P1 | `ui_recognize_page.cpp` 结果卡 lambda（129–351 行，约 220 行） | 单 lambda 混杂 5 种职责：警示横幅、三按钮（含清空）、问题块判定、原文三分支渲染、译文渲染 | 12-08 回退选中复制功能时 `git checkout` 整文件回退，**误伤了同文件的清空/折叠实现**，被迫重做一遍 |
| P2 | `engines/onnx/ort_engine.cpp`（982 行） | ORT 动态加载、会话生命周期、几何工具、图像增强、rec 张量准备、CTC 解码全部堆在一个文件；纯逻辑无测试覆盖 | `enhanceCrop`、rec 批处理准备、CTC 解码只能靠「跑整条 OCR」验证，回归成本以分钟计 |

两者都是**规模增长带来的粒度问题**，不是设计缺陷；仓库已有成功先例（`core/block_dedup.hpp`、`engines/onnx/det_tile.cpp`、`core/refine_select.hpp` 均为「纯逻辑头/独立源文件 + 独立测试目标」模式），本计划就是把这两个文件对齐到该模式。

---

## 二、P1：拆分识别页结果卡

### 2.1 现状

`renderRecognizePage()` 内 `card_result` 的 lambda（129–351 行）依次做：

1. **警示横幅**（132–171）：`needReview` 判定 + 四选一文案 + rect/text 叠层；
2. **三按钮行**（176–245）：复制OCR / 复制翻译 / 清空（清空含 15 个字段归零）；
3. **问题块判定**（247–262）：`blockIsSuspicious` + `hasSegs` + `anySuspicious`（横幅与原文渲染共用）；
4. **原文区块**（264–320）：标签行 + 折叠按钮 + 三分支内容（空 / 分段着色 / 整体）；
5. **译文区块**（322–350）：标签行 + 折叠按钮 + 单文本内容。

原文与译文两个区块结构同构（标签行 + 折叠按钮 + 内容区），各约 55 行，是明显的重复模式。

### 2.2 拆分方案

全部为 `app` 命名空间下的文件内静态辅助函数（不进头文件，作用域最小化），结果卡 lambda 变成约 10 行的编排器：

```cpp
// ── 新增：文件内静态辅助（ui_recognize_page.cpp 内部）──

// 警示判定（纯逻辑，无 UI）：供横幅与原文分段渲染共用，消除两处重复。
struct OrigWarnInfo {
    bool needReview = false;   // 顶部横幅是否显示
    bool hasSegs = false;      // 分段信息可用（segs 与 blocks 一一对应）
    bool anySuspicious = false; // 存在需标黄的段
};
OrigWarnInfo computeOrigWarn(const RenderState& rs);

// 横幅文案（纯逻辑）：按 l1/低置信组合选文案，返回 std::string（替代 char[112]）。
std::string buildWarnText(const RenderState& rs, const OrigWarnInfo& info);

// 区块 1：警示横幅（依赖 computeOrigWarn / buildWarnText）
void renderWarnBanner(eui::Ui& ui, float inW, const RenderState& rs, const OrigWarnInfo& info);

// 区块 2：三按钮行（复制OCR / 复制翻译 / 清空）
void renderResultActions(eui::Ui& ui, float inW, const RenderState& rs, AppState& live);

// 区块 3+4：通用「标签行 + 折叠按钮 + 内容区」。
// 原文与译文结构同构，用参数化复用；内容以回调注入（原文三分支、译文单分支）。
void renderCollapsibleBlock(eui::Ui& ui, float inW,
                            const std::string& labelId, const char* labelText,
                            const std::string& foldBtnId, bool collapsed,
                            bool (*toggle)(AppState&),   // 返回取反后的折叠态
                            const std::function<void()>& renderContent);

// 原文内容区：三分支（空 / 分段着色 / 整体）
void renderOriginalContent(eui::Ui& ui, float inW, const RenderState& rs,
                           const OrigWarnInfo& info, float fs13);
```

拆分后结果卡 lambda 主体：

```cpp
widgets::addCard(ui, "card_result", "识别结果", style, inW, [&]() {
    const OrigWarnInfo wi = computeOrigWarn(rs);
    if (wi.needReview) renderWarnBanner(ui, inW, rs, wi);
    renderResultActions(ui, inW, rs, live);
    renderCollapsibleBlock(ui, inW, "lbl_orig", "── 原文 ──", "btn_fold_orig",
                           rs.collapseOrig,
                           [](AppState& s){ return s.collapseOrig = !s.collapseOrig; },
                           [&]{ renderOriginalContent(ui, inW, rs, wi, fs13); });
    renderCollapsibleBlock(ui, inW, "lbl_trans", "── 译文 ──", "btn_fold_trans",
                           rs.collapseTrans,
                           [](AppState& s){ return s.collapseTrans = !s.collapseTrans; },
                           [&]{ /* 译文单文本，直接内联或再抽一个小函数 */ });
});
```

### 2.3 硬性约束（违反任何一条即为重构失败）

- **元素 ID 全部不变**：`warn_conf_row/bg/txt`、`btn_copy_ocr/trans/clear`、`orig_head`、`lbl_orig`、`btn_fold_orig`、`orig_segs`、`orig_seg_N`、`txt_orig`、`trans_head`、`lbl_trans`、`btn_fold_trans`、`txt_trans`。retained-mode 按字符串 ID 跨帧识别，改名 = 行为变化。
- **构建顺序不变**：`hitTest` 逆序遍历（后构建先命中），按钮/文本的相对顺序不能动。
- **锁语义不变**：清空仍在一次 `g_stateMtx` 加锁内完成 15 个字段归零；复制仍是「锁内取文本 → 锁外 `setClipboardText` → 锁内写状态」。
- **折叠回调只写 `live`**，不在回调里调 `requestUpdate` 之外做任何事（与现状一致）。

### 2.4 步骤与验收

| 步骤 | 动作 | 验收 |
|---|---|---|
| 1a | 抽 `computeOrigWarn` + `buildWarnText`（纯逻辑） | 编译；横幅文案四种组合与改前逐字一致 |
| 1b | 抽 `renderResultActions`（三按钮 + 清空） | 编译；三按钮点击行为与改前一致 |
| 1c | 抽 `renderCollapsibleBlock`，原文/译文共用 | 编译；两区块独立折叠/展开、清空后复位 |
| 1d | 抽 `renderOriginalContent`（三分支） | 编译；问题块标黄范围与改前一致 |
| 回归 | 手动跑一遍 | ① 正常图识别 → 结果正常色；② 制造低置信块（低对比度图）→ 横幅 + 标黄；③ 清空归零 + 磁贴显示 `—`；④ 折叠原文再折叠译文互不影响 |

预计净效果：结果卡 lambda 从 220 行降到约 10 行；`ui_recognize_page.cpp` 总行数基本持平（函数总行数不变，但单函数复杂度大降）。

---

## 三、P2：ort_engine.cpp 纯逻辑抽取

### 3.1 现状盘点（982 行）

| 区段 | 行范围 | 性质 | 可测性 |
|---|---|---|---|
| 工具（`toWide`/`polyArea`/`polyLength`/`getMiniBoxes` 等） | 69–151 | 纯几何，匿名 ns | 部分可测（依赖 cv） |
| `start`/`stop` | 200–343 | ORT 生命周期 | 不可测（DLL 加载） |
| `detPostprocess`/`detectOneTile`/`cropQuad` | 351–534 | 依赖 cv + ORT | 不可测 |
| `refineDiagLog` | 546–565 | 文件 IO 日志 | 不需测 |
| **`enhanceCrop`** | 575–584 | **纯 cv 变换**（BGR2GRAY + CLAHE + GRAY2BGR） | 可测（仅依赖 OpenCV） |
| `refineBlocks` | 586–734 | 混合：候选筛选（已抽 `refine_select.hpp`）+ **crop 构建循环（616–649）** + **rec 批处理张量准备（655–682）** + ORT 调用 | 后两段可测 |
| **`ctcDecode`** | 738–759 | **纯数组 → 文本**（probs + kDictSize） | 完全可测，零依赖 |
| `recognize` | 767–980 | 主流程编排 | 集成级 |

### 3.2 抽取方案（按依赖方向分三个独立单元）

#### 单元 A：`core/ctc_decode.hpp`（零依赖，优先级最高）

把 CTC 解码逻辑从 `OnnxEngine::ctcDecode` 抽出为自由函数：

```cpp
// 纯逻辑：概率矩阵 [T × (kDictSize+2)] → 文本 + 平均置信度。
// 去重规则：相邻同 index 合并、blank(字典末位+1) 断开；置信度取非 blank 均值。
struct CtcDecodeResult { std::string text; double confidence; };
CtcDecodeResult ctcDecodeProbs(const float* probs, int t, int dictSize);
```

- 头文件内联实现（与 `block_dedup.hpp` 同模式），`kDictSize` 由参数传入而非常量，解除对 onnx 常量头的依赖。
- `OnnxEngine::ctcDecode` 改为一行转发（保持成员签名不变，`recognize`/`refineBlocks` 两处调用点不动）。
- **新增 `ctc_decode_test`**（照 `block_dedup_test` 模式）：断言至少覆盖——空输入、全 blank、相邻重复合并、blank 断开、置信度均值、长序列。目标 20+ 断言。

#### 单元 B：`engines/onnx/enhance_crop.hpp`（仅依赖 OpenCV）

```cpp
// 低置信块定向增强：BGR → 灰度 → CLAHE(2.0, 8×8) → GRAY2BGR。
// 保持 3 通道以复用 rec 的归一化路径，模型输入形状不变。
cv::Mat enhanceCrop(const cv::Mat& crop);
```

- 从 `ort_engine.cpp` 的静态函数原样移出；`refineBlocks` 中 `if (p.enhance) c = enhanceCrop(c);` 调用点不变。
- **新增 `enhance_crop_test`**：断言——输出尺寸/通道数不变、灰度图输入下输出与输入逐像素相等（CLAHE 对均匀图近似恒等，用容差）、全黑/全白图不崩溃。
- CMake 目标链接 `${OCRQF_OPENCV_LIB}`（照 `make_lowcontrast_img` 的模式）。

#### 单元 C：`core/refine_crop.hpp`（纯几何，零依赖）

把 `refineBlocks` 内 616–649 行的「多边形 → 放大外接矩形 → 四角 quad」循环抽为纯函数：

```cpp
// 给定块多边形与图像尺寸，返回放大 scale 倍后的裁剪矩形（中心扩展、越界裁剪）。
// 返回 false 表示矩形太小（<4px）应跳过该块。
// 只算几何，不做透视/IO——cropQuad 仍留在引擎内。
bool refineCropRect(const std::vector<std::pair<int,int>>& poly,
                    int imgW, int imgH, double scale,
                    int& x0, int& y0, int& w, int& h);
```

- `refineBlocks` 循环改为：调 `refineCropRect` → 构造 quad → `cropQuad`（不变）。
- **新增 `refine_crop_test`**（零依赖，最便宜）：正中块、贴边块（越界裁剪）、超小块（返回 false）、退化多边形、scale=1 与原外接矩形一致。目标 15+ 断言。

#### 明确不做（避免范围蔓延）

- **rec 批处理张量准备（655–682）暂不抽**：它与 `kRecH`/`kMaxImgW`/batch 内存布局强耦合，且与 `recognize` 主流程里的同段代码重复——要抽就得两处一起抽成 `RecBatchBuilder`，属于更大的改动，留待 P3。本次只在计划里记录，不动。
- `detPostprocess`（84 行）不动：它依赖 `det_tile` 已有模块与 ORT 输出布局，拆分收益低。
- 会话选项组装（259–281）不抽：只有 20 行且强依赖 `ort_` 指针。

### 3.3 CMake 增量（三个测试目标，照既有模式）

```cmake
# CTC 解码测试（纯逻辑，零依赖）
add_executable(ctc_decode_test app/ctc_decode_test.cpp)
# 增强预处理测试（依赖 OpenCV）
add_executable(enhance_crop_test app/enhance_crop_test.cpp)
target_link_libraries(enhance_crop_test PRIVATE ${OCRQF_OPENCV_LIB})
# refine 裁剪矩形几何测试（纯逻辑，零依赖）
add_executable(refine_crop_test app/refine_crop_test.cpp)
# 三个目标统一：target_include_directories + /utf-8 + NOMINMAX（照抄现有块）
```

### 3.4 步骤与验收

| 步骤 | 动作 | 验收 |
|---|---|---|
| 2a | 抽单元 A（CTC）+ 测试 | `ctc_decode_test` 全绿；`ninja OCR_qf.exe` 通过 |
| 2b | 抽单元 C（refine 几何）+ 测试 | `refine_crop_test` 全绿 |
| 2c | 抽单元 B（enhanceCrop）+ 测试 | `enhance_crop_test` 全绿 |
| 回归 | 端到端 | 用 `make_lowcontrast_img` 生成低对比度图，`rec.enhance` 开/关各识别一次，结果与改前一致（refine 日志 `OCR_qf_diagnose.log` 的 candidates/replaced 数字不变） |

预计净效果：`ort_engine.cpp` 减少约 120 行（575–584 + 616–649 循环体 + 738–759），且三块纯逻辑获得毫秒级回归能力；引擎文件剩余部分职责收敛为「ORT 生命周期 + 推理编排」。

---

## 四、执行顺序、提交与回滚

| 提交 | 内容 | 独立可回滚性 |
|---|---|---|
| `refactor(ui): 结果卡拆分为静态辅助函数` | P1 全部（1a–1d） | 是——纯 UI 重排，`git revert` 即可 |
| `refactor(onnx): 抽取 CTC/增强/裁剪几何为纯逻辑单元并补单测` | P2 全部（2a–2c） | 是——三个头文件 + 三个测试，引擎内只留转发 |

**建议分两次提交**（而非一次大提交），理由：P1 只影响 GUI、P2 只影响引擎，出问题时可单独定位；且本次对话已证明「大改动 + 整文件回退」会互相误伤。

**每步统一验证命令**（本机构建约定，`cmake --build` 在 VS Insiders 2026 下会触发 MSBuild Access violation）：

```bash
export INCLUDE="E:/Functional/IntelliJ IDEA 2024.3.6/project/OCR_qf/engines/onnx/deps/include;C:/Program Files (x86)/Windows Kits/10/Include/10.0.26100.0/{ucrt,um,shared,winrt};E:/Functional/Microsoft Visual Studio/Insiders/VC/Tools/MSVC/14.51.36231/include"
export LIB="C:/Program Files (x86)/Windows Kits/10/Lib/10.0.26100.0/{um,ucrt}/x64;E:/Functional/Microsoft Visual Studio/Insiders/VC/Tools/MSVC/14.51.36231/lib/x64"
export PATH="$PATH:/c/Program Files (x86)/Windows Kits/10/bin/10.0.26100.0/x64"
cd build && ninja OCR_qf.exe ctc_decode_test enhance_crop_test refine_crop_test
```

**文档同步**（随提交一并做）：`docs/ARCHITECTURE.md` 模块表补三个新头文件与测试目标；`CHANGELOG.md` 不记重构条目（行为无变化，不属用户可见变更）。

---

## 五、风险清单

| 风险 | 概率 | 缓解 |
|---|---|---|
| P1 拆分时改变元素构建顺序 → 命中/绘制变化 | 中 | 验收项明确「ID 不变 + 顺序不变」；手动回归覆盖按钮点击 |
| P2 单元 A 抽取时 `dictSize` 参数化引入常量不一致 | 低 | `kDictSize` 在两处（`ort_engine.cpp` 与新头文件）都从同一配置源取值，测试覆盖边界 |
| 三个新测试目标拖慢构建 | 极低 | 均为单文件小目标，`ninja` 增量构建毫秒级 |
| 回退选中复制的教训重演（误伤无关改动） | 低 | 分两次提交；每提交前 `git diff` 确认只含本步改动 |