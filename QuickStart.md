# OCR_qf v1.0.2 — 快速上手

OCR_qf 是一个基于 C++17 的 **OCR + 翻译** 工具，核心思想是 **"一套核心逻辑，四种部署形态"**：
`OCR_qf.exe`（GUI）/ `ocr_qf_cli.exe`（命令行）/ `ocr_qf_http.exe`（HTTP 服务）/ `ocr_qf_api.dll`（动态库）。
内置四种 OCR 引擎：`tiny` / `paddle` / `ai` / `onnx`。

v1.0.2 起 GUI 新增：**关闭时最小化到系统托盘**（点「X」缩进托盘，右键「退出」才真正退出；`config.ini` 的 `ui.tray_on_close` 控制）与**单实例**（重复启动不会开出第二个窗口，只激活已有窗口）。
v1.0.3 起新增：**识别排版纠错**（阅读顺序排序 + 段落聚合，`fullText` 输出）、**低置信度/l1 混淆按块黄色高亮**（结果卡警示横幅 + 分段着色）、**onnx 大图分块检测**（`det.tile_size`，推荐 512，设置页可开关）。

## 目录布局（扁平）

**所有文件必须同级**（`baseDir = exe/dll 所在目录`，相对路径按此解析）：

```
├── OCR_qf.exe            # 统一入口：默认 GUI，--cli / --http 分发
├── ocr_qf_cli.exe        # CLI（--engine/--image 等）
├── ocr_qf_http.exe       # HTTP 服务
├── ocr_qf_api.dll        # DLL（需 vcruntime140.dll + msvcp140.dll）
├── ocr_qf_api.lib        # DLL 导入库（静态链接宿主用）
├── ocr_qf_bench.exe      # 分段性能基准（可选）
├── config.ini            # 配置（引擎/路径/外部入口开关/HTTP 端口）
├── onnxruntime.dll       # onnx 引擎动态库
├── onnxruntime_providers_shared.dll
├── opencv_world455.dll   # OpenCV 运行时（onnx 引擎 + GUI 依赖）
├── opencv_world4100.dll  # OpenCV 运行时（备用）
├── assets/models/PP-OCRv6_tiny/
│   ├── det/det.onnx      # 检测模型
│   └── rec/rec.onnx      # 识别模型
└── config.ini
```

## 第一步：GUI

双击 `OCR_qf.exe` 启动图形界面（EUI-NEO）。截图 → 选引擎（tiny/paddle/ai/onnx）→ 识别 → 翻译 → 复制到剪贴板。
在「设置」页可调整字体大小、引擎路径（含 onnx 模型目录 / onnxruntime.dll 路径）与大图分块检测开关。

## 第二步：CLI（最快上手）

```bash
ocr_qf_cli.exe --engine onnx --image icon.png --no-translate
```

- 输出单行 JSON：`{"ok":true,"original_text":"...","blocks":[{"text":"...","confidence":0.95,"box":[x,y,w,h]},...],...}`
- `--engine`：`tiny` / `paddle` / `ai` / `onnx`（默认 `onnx`，冷启动 ~308ms）
- `--no-translate`：跳过翻译，仅识别
- 退出码：`0` 成功 / `2` 参数错误 / `4` 引擎启动失败 / `5` OCR 失败 / `6` 翻译失败（识别结果仍返回）/ `7` 输入读取失败

## 第三步：HTTP 服务

```bash
ocr_qf_http.exe            # 启动常驻 HTTP 服务（默认 8080，见 config.ini）
B64=$(base64 -w 0 icon.png)
curl -s -X POST http://localhost:8080/ocr \
  -H "Content-Type: application/json" \
  -d "{\"image_base64\":\"$B64\",\"engine\":\"onnx\"}"
```

返回与 CLI 相同结构的 JSON。详见 `docs/USAGE_GUIDE.md` §6。

## 第四步：DLL（嵌入宿主）

```c
#include "dll/ocr_qf_api.hpp"

int rc = ocr_qf_init(NULL);              // 加载配置（DLL 目录 config.ini）
char out[65536]; size_t out_len = 0;
rc = ocr_qf_ocr_file("icon.png", 0, NULL, out, sizeof(out), &out_len);
if (rc == 0) { /* out 是 UTF-8 JSON，解析 original_text */ }
ocr_qf_shutdown();
```

DLL 场景需同目录 `vcruntime140.dll` + `msvcp140.dll`。详见 `docs/USAGE_GUIDE.md` §7。

## 引擎与性能

| 引擎 | 冷启动 | OCR 识别 | 说明 |
|---|---|---|---|
| `onnx` | **~308 ms** | ~200 ms | 原生 C++ ONNX Runtime，无子进程 |
| `tiny` | ~6158 ms | ~200 ms | Python 子进程 + 模型 |
| `paddle` | ~5801 ms | ~200 ms | 外部 exe + 模型 |
| `ai` | 0 ms | ~4000 ms | 依赖外部 LLM 服务 |

> onnx 冷启动比 tiny/paddle 快约 **20 倍**。热调用（引擎常驻复用）实测 ~0.06s。

## 配置

编辑 `config.ini`（重启生效）：

- `engine=Onnx`：默认引擎
- `paths.onnx_model_dir=assets/models/PP-OCRv6_tiny`：onnx 模型目录（需含 `det/det.onnx` + `rec/rec.onnx`）
- `paths.onnx_runtime=`：onnxruntime.dll 路径（空时按 `runtime/` → `engines/onnx/runtime/` → 当前目录自动探测）
- `det.tile_size=0`：onnx 大图分块检测（`0` 关闭；`512` 推荐，设置页「大图分块检测」开关）
- `external.cli.enabled` / `external.http.enabled` / `external.dll.enabled`：外部入口开关
- `translate.*` / `ai.*`：翻译后端与 AI 服务商参数

## 完整文档

| 文档 | 内容 |
|---|---|
| `docs/USAGE_GUIDE.md` | **主使用文档**：四形态同等深度 + 架构 + 错误码 + 构建部署 + 性能 |
| `docs/ARCHITECTURE.md` | 架构文档：分层 / 模块 / 数据流 / 线程模型 / 关键常量 |
| `docs/TESTING.md` | 测试文档：单元测试清单与运行方式 |
| `README.md` | 项目总览与文档索引 |
