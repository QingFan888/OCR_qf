# OCR_qf 快速上手

> 本文是 5 分钟上手指南。完整说明见 [`docs/USAGE_GUIDE.md`](docs/USAGE_GUIDE.md)（主使用文档）。

OCR_qf 是一个基于 C++17 的 **OCR + 翻译** 工具，核心思想是 **"一套核心逻辑，四种部署形态"**：
`OCR_qf.exe`（GUI）/ `ocr_qf_cli.exe`（命令行）/ `ocr_qf_http.exe`（HTTP 服务）/ `ocr_qf_api.dll`（动态库）。
内置两种 OCR 引擎：`ai` / `onnx`（2026-12-09 起 tiny / paddle 路线已移除，引擎层为注册表模式，便于接入新引擎）。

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
├── vcruntime140.dll      # MSVC 运行时（DLL 场景必需）
├── msvcp140.dll
├── assets/models/PP-OCRv6_tiny/
│   ├── det/det.onnx      # 检测模型
│   └── rec/rec.onnx      # 识别模型
└── assets/icon.png       # 窗口/托盘图标
```

## 第一步：GUI

双击 `OCR_qf.exe` 启动图形界面（EUI-NEO）。截图 → 选引擎（ai/onnx，仅列出已安装的）→ 识别 → 翻译 → 复制到剪贴板。
「设置」页为窗内化形态（图标栏侧栏 + 横排标签带），可调整字体大小、引擎路径（含 onnx 模型目录 / onnxruntime.dll 路径）、大图分块检测、低置信度二次识别与推理线程数；「应用」卡提供**重启**与**退出**按钮（保存配置并重启应用，让会话级设置生效）。系统托盘右键菜单为「显示 / 重启 / 退出」。

## 第二步：CLI（最快上手）

```bash
ocr_qf_cli.exe --engine onnx --image icon.png --no-translate
```

- 输出单行 JSON：`{"ok":true,"original_text":"...","blocks":[{"text":"...","confidence":0.95,"box":[x,y,w,h]},...],...}`
- `--engine`：`ai` / `onnx`（缺省读 `config.ini`）
- `--no-translate`：跳过翻译，仅识别
- **无头抓屏**（2026-12-09 新增）：`--capture-full`（整屏）/ `--capture-window <标题>`（窗口）/ `--capture-rect X,Y,W,H`（矩形）直接截屏识别，无需先存图
- 退出码：`0` 成功 / `2` 参数错误 / `4` 引擎启动失败 / `5` OCR 失败 / `6` 翻译失败（识别结果仍返回）/ `7` 输入读取失败 / `8` 抓屏失败

## 第三步：HTTP 服务

```bash
ocr_qf_http.exe            # 启动常驻 HTTP 服务（默认 8080，见 config.ini）
B64=$(base64 -w 0 icon.png)
curl -s -X POST http://localhost:8080/ocr \
  -H "Content-Type: application/json" \
  -d "{\"image_base64\":\"$B64\",\"engine\":\"onnx\"}"

# 服务器抓屏 + 识别一步到位（2026-12-09 新增）
curl -s -X POST http://localhost:8080/ocr_capture \
  -H "Content-Type: application/json" \
  -d '{"source":"full","engine":"onnx"}'

# 第三方工具直连（2026-12-09 新增兼容路由）
# Umi-OCR 兼容：StarPie 等工具「自定义 HTTP」填 http://localhost:8080/api/ocr
curl -s -X POST http://localhost:8080/api/ocr \
  -H "Content-Type: application/json" \
  -d "{\"base64\":\"$B64\"}"
# OpenAI 兼容：各类 AI 客户端当 vision 端点连（注意 OCR_qf 无 VLM，只返回识别文本）
curl -s -X POST http://localhost:8080/v1/chat/completions \
  -H "Content-Type: application/json" \
  -d "{\"model\":\"ocr-qf\",\"messages\":[{\"role\":\"user\",\"content\":[{\"type\":\"image_url\",\"image_url\":{\"url\":\"data:image/png;base64,$B64\"}}]}]}"
```

返回与 CLI 相同结构的 JSON。详见 [`docs/USAGE_GUIDE.md`](docs/USAGE_GUIDE.md) §6。
兼容路由的完整契约（字段 / 状态码 / 能力边界）见 [`docs/API_REFERENCE.md`](docs/API_REFERENCE.md) §1.12 / §1.13。

> **访问令牌**：默认 `bind=127.0.0.1`（仅本机）时令牌可选；改成 `0.0.0.0` 或局域网 IP 时**必须**配置令牌（≥8 位），否则服务拒绝启动。推荐 `--token-file <path>` 或环境变量 `OCR_QF_HTTP_TOKEN`，客户端经 `X-OCR-QF-Token` 请求头传递——`--token <t>` 会出现在进程命令行里，同机任何能列进程的用户都看得到。详见 [`docs/API_REFERENCE.md`](docs/API_REFERENCE.md) §1.1。

## 第四步：DLL（嵌入宿主）

```c
#include "dll/ocr_qf_api.hpp"

int rc = ocr_qf_init(NULL);              // 加载配置（DLL 目录 config.ini）
char out[65536]; size_t out_len = 0;
rc = ocr_qf_ocr_file("icon.png", 0, NULL, out, sizeof(out), &out_len);
if (rc == 0) { /* out 是 UTF-8 JSON，解析 original_text */ }
ocr_qf_shutdown();
```

DLL 场景需同目录 `vcruntime140.dll` + `msvcp140.dll`。详见 [`docs/USAGE_GUIDE.md`](docs/USAGE_GUIDE.md) §7。

## 引擎与性能

| 引擎 | 冷启动 | OCR 识别 | 说明 |
|---|---|---|---|
| `onnx` | **~308 ms** | ~200 ms | 原生 C++ ONNX Runtime，无子进程 |
| `ai` | 0 ms | ~4000 ms | 依赖外部 LLM 服务 |

> 热调用（引擎常驻复用）实测 ~0.06s。

## 配置

编辑 `config.ini`（改后重启生效，也可用 GUI 设置页「应用」卡的重启按钮）：

- `engine=Onnx`：默认引擎
- `paths.onnx_model_dir=assets/models/PP-OCRv6_tiny`：onnx 模型目录（需含 `det/det.onnx` + `rec/rec.onnx`）
- `paths.onnx_runtime=`：onnxruntime.dll 路径（空时按 `runtime/` → `engines/onnx/runtime/` → 当前目录自动探测）
- `det.tile_size=384`：onnx 大图分块检测（`0` 关闭；默认 `384`，设置页「大图分块检测」开关）
- `rec.refine=1` / `rec.refine_threshold=0.75` / `rec.enhance=1`：低置信度二次识别与定向增强（默认开启；见设置页「引擎路径」卡）
- `rec.intra_threads=0` / `rec.graph_opt=1`：ORT 推理线程数与图优化等级（`0` = 自动，引擎按 min(逻辑核数, 8) 显式设线程；图优化默认开启；需重启引擎）
- `rec.arena_limit_mb=2048`：ORT CPU 内存 arena 上限（MB，默认 2048）
- `external.cli.enabled` / `external.http.enabled` / `external.dll.enabled`：外部入口开关（由 `OCR_qf.exe --cli` / `--http` 在转发前检查；直接调用 `ocr_qf_cli.exe` / `ocr_qf_http.exe` 会绕过，开关不生效）
- `external.http.port=8080` / `external.http.bind=127.0.0.1` / `external.http.token=`：HTTP 端口（须 1~65535 纯数字）/ 绑定地址（非回环值必须配令牌）/ 访问令牌
- `translate.*` / `ai.*`：翻译后端与 AI 服务商参数

## 从源码构建（可选）

需要 MSVC + Ninja + CMake；GUI 目标另需 EUI-NEO v0.6.7 二进制 SDK。完整步骤见 [`README.md`](README.md)「构建步骤」与 [`docs/USAGE_GUIDE.md`](docs/USAGE_GUIDE.md) §8。

```bash
cd build
cmake -G Ninja -DCMAKE_CXX_FLAGS="/MD /EHsc" ..   # 无 EUI-NEO SDK 时加 -DOCRQF_BUILD_GUI=OFF
ninja tests && ctest --output-on-failure          # 20 个单元测试目标（本地 ctest 20 项；CI 无运行时 dll，ctest 18 项）
```

`OCRQF_BUILD_GUI=OFF` 会跳过 GUI 目标（`OCR_qf.exe` 不生成），其余 CLI/HTTP/DLL 与全部单元测试照常构建——CI 用的就是这个组合。

## 完整文档

| 文档 | 内容 |
|---|---|
| [`docs/USAGE_GUIDE.md`](docs/USAGE_GUIDE.md) | **主使用文档**：四形态同等深度 + 架构 + 错误码 + 构建部署 + 性能 |
| [`docs/ARCHITECTURE.md`](docs/ARCHITECTURE.md) | 架构文档：分层 / 模块 / 数据流 / 线程模型 / 关键常量 |
| [`docs/API_REFERENCE.md`](docs/API_REFERENCE.md) | API 参考：HTTP 路由 / DLL C ABI / CLI 参数完整契约 |
| [`docs/TESTING.md`](docs/TESTING.md) | 测试文档：单元测试清单、`ctest` 运行方式、CI 覆盖范围与缺口 |
| [`docs/DEVELOPMENT.md`](docs/DEVELOPMENT.md) | 开发指南：仓库布局与落位约定 / 构建 / 测试速览 / 提交约定 / 已知坑 |
| [`README.md`](README.md) | 项目总览与文档索引 |