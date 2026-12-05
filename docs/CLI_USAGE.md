# OCR_qf 任务1：CLI 命令工具（`ocr_qf_cli.exe`）使用说明

> 本文档只覆盖**任务1**（CLI 命令工具）。任务2（HTTP API）、任务3（DLL）完成后再合并整理。
>
> 代码位置：`cli/main.cpp`、`core/cli_utils.{hpp,cpp}`
> 构建产物：`build/ocr_qf_cli.exe`

---

## 1. 设计定位

`ocr_qf_cli.exe` 是一个**独立于 GUI** 的命令行工具。它只链接项目的核心逻辑层：

```
OCR_qf.exe（GUI）：  core + engines + app/main.cpp + EUI-NEO
ocr_qf_cli.exe：    core + engines   ← 只保留这两层，不依赖任何 UI
```

真正干活的代码（OCR 识别、翻译）位于 `core/ocr_engine.cpp`、`core/translator.cpp`、`engines/*`，它们是**无 UI 依赖的纯 C++**。把它们单独编译成一个可执行文件，就能脱离 EUI-NEO 框架独立运行，被脚本 / CI / 其他程序调用。

---

## 2. 为什么单独写一个程序

### 好处

| 好处 | 说明 |
|---|---|
| **进程隔离** | CLI 崩溃不会拖垮 GUI；GUI 崩溃也不影响 CLI，两者生命周期完全独立。 |
| **轻量** | 不加载 EUI-NEO / GLFW / OpenGL，启动快、占用小（可执行文件仅约 182 KB）。 |
| **易被调用** | 标准 `CreateProcess` / `system()` / Python `subprocess` 即可调用；输出单行 JSON，天然适配管道（`| jq`、`json.loads`）。 |
| **无显示器依赖** | GUI 的"截图源"需要交互式覆盖窗，CLI 天然规避——只接受文件 / 剪贴板 / 文本输入。 |
| **退出码规范** | 0/2/4/5/6/7 精确表达失败原因，调用方可按 `exit != 0` 分支处理。 |
| **配置独立** | 可传 `--config` 指向任意配置文件，不影响 GUI 的 `build/config.ini`。 |

### 坏处

| 坏处 | 说明 |
|---|---|
| **引擎重复加载** | 每次调用都要重新 `start()` 引擎（tiny 首次约 2–5s，paddle 约 3–10s，onnx 约 0.3s 冷启动）。GUI 和 CLI 各自维护一份引擎实例，内存翻倍。 |
| **无常驻** | CLI 是一次性进程，用完即 `stop()`，无引擎热缓存；连续多次调用开销大。 |
| **无并发** | 每次调用是独立进程，无法共享引擎状态；高并发场景需多实例。 |
| **部署体积** | `build/` 需同时维护 `OCR_qf.exe` 和 `ocr_qf_cli.exe`，共享同一份运行时依赖（`runtime/python/`、`assets/models/`、`engines/paddle/`）。 |
| **配置同步** | CLI 与 GUI 各自读 `config.ini`，部署时需确保两边一致。 |

> 这些"坏处"正是后续**任务2（HTTP API）**和**任务3（DLL）**要解决的——通过常驻服务 / 库内嵌消除重复加载与无并发问题。

---

## 3. 用法

### 基本形式

```bash
ocr_qf_cli.exe [输入] [选项]
```

### 输入来源（四选一，必须提供其一）

| 参数 | 说明 |
|---|---|
| `--image <file>` | PNG/BMP 图片文件（走 OCR） |
| `--clipboard-image` | 系统剪贴板中的图片（走 OCR） |
| `--text <string>` | 直接传入待翻译文本（跳过 OCR） |
| `--clipboard-text` | 系统剪贴板中的文字（跳过 OCR） |

### 选项

| 参数 | 说明 | 默认 |
|---|---|---|
| `--engine <tiny\|paddle\|ai\|onnx>` | OCR 引擎（`onnx` = 原生 C++ ONNX Runtime，无 Python 子进程） | 读 `config.ini` |
| `--backend <mymemory\|onlineapi\|localhttp\|llamacpp>` | 翻译后端 | 读 `config.ini` |
| `--source-lang <code>` | 源语言（如 `auto` / `en` / `zh-CN`） | 读 `config.ini` |
| `--target-lang <code>` | 目标语言（如 `zh-CN` / `en`） | 读 `config.ini` |
| `--no-translate` | 只做识别/原文，跳过翻译 | 否 |
| `--config <path>` | 指定配置文件 | `exe 目录/config.ini` |
| `--help` / `-h` | 显示帮助 | — |
| `--version` / `-v` | 显示版本 JSON | — |

### 示例

```bash
# 识别图片（paddle 引擎，不翻译）
./build/ocr_qf_cli.exe --image shot.png --engine paddle --no-translate

# 识别图片（onnx 引擎，原生 C++ ONNX Runtime，无 Python 子进程）
./build/ocr_qf_cli.exe --image shot.png --engine onnx --no-translate

# 剪贴板图片 → 翻译成英文
./build/ocr_qf_cli.exe --clipboard-image --backend mymemory --target-lang en

# 纯文本翻译
./build/ocr_qf_cli.exe --text "你好世界" --backend mymemory --target-lang zh-CN

# 指定自定义配置文件
./build/ocr_qf_cli.exe --image shot.png --config D:/cfg.ini
```

---

## 4. 输出

**stdout 仅一行 JSON**（引擎初始化日志走 **stderr**），可直接 `| jq` 或 Python `json.loads` 解析。

### 成功输出字段

| 字段 | 类型 | 说明 |
|---|---|---|
| `ok` | bool | 恒为 `true`（成功路径） |
| `input` | string | 输入描述（如 `image:shot.png` / `text` / `clipboard-image`） |
| `engine` | string | 所用 OCR 引擎 |
| `translate_backend` | string | 所用翻译后端 |
| `original_text` | string | 识别结果 / 原文（块间以换行拼接） |
| `blocks` | array | 识别块：`[{text, confidence, box:[x,y,w,h]}, ...]`（纯文本输入时为空数组） |
| `has_confidence` | bool | 是否有置信度（纯文本输入为 `false`） |
| `confidence` | number | 各块置信度均值（无置信度时为 `0.0`） |
| `translated_text` | string | 翻译结果（未翻译/翻译失败时为空串） |
| `translation_ok` | bool | 翻译是否成功 |
| `translation_error` | string | 翻译失败原因（成功时为空串） |
| `engine_start_ms` | number | 引擎启动耗时（纯文本输入为 0） |
| `ocr_ms` | number | OCR 识别耗时（纯文本输入为 0） |
| `translate_ms` | number | 翻译耗时（未翻译为 0） |
| `total_ms` | number | 总耗时 |
| `timestamp` | string | 本地时间（ISO 8601，如 `2026-12-05T13:58:03`） |

### 失败输出（仅 stdout 单行 JSON）

| 场景 | `error` 字段 | `error_code` |
|---|---|---|
| 引擎启动失败 | `OCR 引擎启动失败 (<engine>)` | `4` |
| OCR 识别失败 | `OCR 失败: <reason>` | `5` |

---

## 5. 退出码

| 退出码 | 含义 |
|---|---|
| `0` | 成功 |
| `1` | 未分类错误（异常） |
| `2` | 参数/用法错误（缺参数、未知参数、输入来源冲突） |
| `4` | OCR 引擎启动失败 |
| `5` | OCR 识别失败 |
| `6` | 翻译失败（识别/原文成功，但翻译失败；**仍输出识别结果**） |
| `7` | 输入读取失败（文件不存在 / 剪贴板为空） |

---

## 6. 在 Python 中调用

```python
import subprocess, json

r = subprocess.run(
    ["./build/ocr_qf_cli.exe", "--image", "shot.png", "--engine", "paddle", "--no-translate"],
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

## 7. 配置要点

- **默认配置**：读取 `exe 目录/config.ini`（即 `build/config.ini`）；`--config` 可覆盖。
- **路径解析**：相对路径按 exe 目录解析，从任意工作目录启动都能找到内置引擎 / 模型。
- **Python 回退**：内置 `runtime/python/Scripts/python.exe` 优先，缺失时回退到 `E:/Functional/ppocr_venv/Scripts/python.exe`。
- **命令行覆盖**：`--engine` / `--backend` / `--source-lang` / `--target-lang` / `--no-translate` 覆盖 `config.ini` 对应项。
- **无常驻**：单次运行即退出，OCR 引擎用完即 `stop()`。
- **翻译失败不影响识别**：`exit 6` 时 JSON 仍含完整识别数据，调用方可据此降级处理。

---

## 8. 验证（已通过）

| 用例 | 预期 | 实际 |
|---|---|---|
| `--help` / `--version` | 帮助 / 版本 JSON | ✅ |
| 无输入 | exit 2 + 帮助 | ✅ |
| 未知参数 `--bogus` | exit 2 | ✅ |
| 未知引擎 `--engine foo` | exit 2 | ✅ |
| 双输入源（`--text` + `--clipboard-image`） | exit 2 | ✅ |
| 文件不存在 | exit 7 | ✅ |
| 真实截图 + paddle 引擎 | exit 0，JSON 可解析 | ✅ |
| stdout 纯度 | 单行纯 JSON，日志在 stderr | ✅ |
| 翻译失败（无外网） | exit 6 + `translation_error` 字段 | ✅ |
