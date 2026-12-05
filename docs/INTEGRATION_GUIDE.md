# OCR_qf 外部集成使用说明（全部方法）

> 本文档合并整理任务1（CLI）、任务2（HTTP API）、任务3（DLL）的全部使用方法。
> 分任务文档保留：`docs/CLI_USAGE.md`、`docs/HTTP_API_USAGE.md`、`docs/DLL_USAGE.md`（内容与本文一致，可只保留本文件）。
>
> | 产物 | 代码位置 | 构建产物 |
> |---|---|---|
> | 统一入口 | `app/launcher.cpp` | `build/OCR_qf.exe` |
> | CLI 命令工具 | `cli/main.cpp`、`core/cli_utils.{hpp,cpp}` | `build/ocr_qf_cli.exe` |
> | HTTP API 服务 | `http/main.cpp` | `build/ocr_qf_http.exe` |
> | DLL 动态链接库 | `dll/ocr_qf_api.hpp`、`dll/ocr_qf_dll.cpp`、`dll/test_dll.cpp` | `build/ocr_qf_api.dll`（约 182 KB） |
>
> 源码层已收拢到 `core/session.{hpp,cpp}` 门面：配置加载、OCR、翻译、JSON 序列化只实现一次，
> CLI / HTTP / DLL 三个入口都调用它（`OcrSession` 提供引擎常驻 + 互斥锁）。
>
> **外部入口开关**：GUI「外部入口」设置页可分别开启/关闭 CLI / HTTP / DLL，并修改 HTTP 端口/地址，
> 全部写入 `config.ini`（`external.*`），统一入口分发前与 DLL init 都会检查开关。

---

## 1. 总览：四种形态

项目共有四个可运行产物，全部复用同一套核心逻辑（`core/` + `engines/`），差异只在"部署形态"：

```
OCR_qf.exe（统一入口）：默认 GUI；--cli / --http 转发给独立 exe（app/launcher.cpp）
  ├─ GUI 模式：      core + engines + app/main.cpp + EUI-NEO
  ├─ --cli 模式：    转发 → ocr_qf_cli.exe（一次性进程）
  └─ --http 模式：   转发 → ocr_qf_http.exe（常驻独立服务）
ocr_qf_api.dll：     core + engines   ← 内嵌到宿主进程
```

### 1.0 统一入口 `OCR_qf.exe`

用户只需记住 `OCR_qf.exe` 一个名字，第一个参数决定行为：

| 命令 | 行为 |
|---|---|
| `OCR_qf.exe` / `OCR_qf.exe --gui` | 启动图形界面（默认） |
| `OCR_qf.exe --cli <参数…>` | 转发到 `ocr_qf_cli.exe`；stdout / stderr / 退出码原样透传 |
| `OCR_qf.exe --http <参数…>` | 转发到 `ocr_qf_http.exe`；常驻服务 |
| `OCR_qf.exe --help` / `-h` / `/?` | 弹窗显示用法 |
| 未知参数 | 弹窗提示后回退到 GUI |

```bash
OCR_qf.exe --cli --image test.png --no-translate
OCR_qf.exe --http --port 8080
```

**实现要点**（C1 方案）：`OCR_qf.exe` 是 WINDOWS 子系统（GUI 要求），CLI/HTTP 保持 CONSOLE 子系统与独立 exe。
launcher 用 `CreateProcessW` 转发，并通过 `STARTF_USESTDHANDLES` 把父进程传入的标准句柄交给子进程——
这样管道 / `>` 重定向下的 stdout 不会丢失；不能用 `AttachConsole`（会把 stdout 重置为 `CONOUT$` 破坏重定向）。
双击启动时标准句柄无效，Windows 会为 console 子进程自动开窗口。DLL 是库，不经过该入口。

| 对比项 | CLI | HTTP | DLL |
|---|---|---|---|
| 部署形态 | 独立 exe | 独立服务进程 | 宿主进程内链接/加载 |
| 引擎生命周期 | 每次调用重新 start/stop | 服务常驻，跨请求复用（热缓存） | 宿主进程内常驻（init→shutdown 之间） |
| 调用方式 | `subprocess` 起进程 | HTTP 请求（curl / fetch / requests） | 函数调用（C ABI / ctypes / P/Invoke） |
| 跨语言 | 仅子进程方式 | 任意语言（HTTP） | 任意语言（C ABI） |
| 并发 | 无（每次独立进程） | 每连接一个线程，OCR 互斥串行 | 宿主内多线程调用，OCR 互斥串行 |
| 崩溃隔离 | 与 GUI 完全独立 | 与 GUI 完全独立 | DLL 异常可能波及宿主（已用互斥锁 + 错误码防护） |
| 启动/首调开销 | 每次 2–10s（引擎初始化） | 仅首次请求 2–10s，之后复用 | 仅首次 OCR 2–10s，之后复用（热调用实测 0.06s） |
| 部署依赖 | exe + 运行时 | exe + 运行时 | dll + `vcruntime140.dll` + `msvcp140.dll` + 运行时 |

**选型建议**：脚本 / CI / 一次性任务 → CLI；跨机器、浏览器、多客户端 → HTTP；宿主应用内嵌集成 → DLL。

### 1.1 四种 OCR 引擎对比

| 引擎 | 实现方式 | 模型 | 冷启动（start） | OCR 识别 | 依赖 |
|---|---|---|---|---|---|
| `tiny` | Python 子进程（PaddleOCR 轻量模型） | `assets/models/PP-OCRv6_tiny` | 约 2–5s | ~150–250ms | `runtime/python/` + `engines/tiny_worker/` |
| `paddle` | 外部 exe（PaddleOCR 高精度） | `engines/paddle/models` | 约 3–10s | ~150–250ms | `engines/paddle/PaddleOCR-json.exe` |
| `ai` | 大模型（OpenAI 兼容 / Doubao / Kimi / Zhipu / Ollama） | 远端 LLM | 视网络 | 视网络 | 远端 API（`ai.*`） |
| `onnx` | 原生 C++ ONNX Runtime（ORT C API 动态加载，无 Python 子进程） | `assets/models/PP-OCRv6_tiny`（det/rec.onnx） | 约 0.3s | ~150–250ms | `engines/onnx/runtime/onnxruntime.dll` + `opencv_world455.dll` |

- **onnx 引擎定位**：与 tiny/paddle 使用**同一份模型**（PP-OCRv6_tiny），但完全用 C++ 在进程内推理，不依赖 Python 子进程——冷启动比 tiny/paddle 快约 20 倍（~0.3s vs ~6s），OCR 识别本身三家速度相近。
- **GPU 可选**：onnx 引擎在 `onnxruntime_providers_cuda.dll` 存在时自动启用 CUDA 执行器，缺失时回退 CPU，保证功能可用。
- **分段基准**：`ocr_qf_bench.exe`（`bench/bench_main.cpp`）直接调用引擎 `start / recognize / stop` 三段分别计时（CLI/HTTP/DLL 的门面每次进程都重载模型，无法分段），`--image <png> --runs N` 可指定图片与次数。

---

## 2. 三者共用的约定

### 2.1 配置

- 三者默认都读 **自身所在目录**（exe 目录 / DLL 目录）的 `config.ini`；CLI/HTTP 可用 `--config` 覆盖，DLL 在 `ocr_qf_init` 时传入路径。
- 相对路径（引擎、模型、Python）一律按自身目录解析，从任意工作目录启动都能找到依赖。
- Python 回退：`runtime/python/Scripts/python.exe` 优先，缺失时回退 `E:/Functional/ppocr_venv/Scripts/python.exe`。
- 配置均不热更新：CLI 一次性进程无此问题；HTTP 改配置需重启；DLL 需 `shutdown` + `init` 重载。
- **外部入口**（GUI「外部入口」设置页管理）：
  - `external.cli.enabled` / `external.http.enabled` / `external.dll.enabled`（默认 `1`）：关闭后统一入口拒绝分发对应形态（弹窗 + 返回 2），DLL 的 `ocr_qf_init` 拒绝初始化。旧配置缺键时默认开启。
  - `external.http.port`（默认 `8080`）/ `external.http.bind`（默认 `127.0.0.1`）：HTTP 服务启动时读取为默认值，命令行 `--port` / `--bind` 优先覆盖；可在 GUI 修改以避免端口冲突。

### 2.2 统一错误码 / 状态体系

CLI 退出码、DLL 返回值、HTTP `error_code` 使用同一套语义：

| 码 | CLI 退出码 | DLL 返回值 | HTTP 状态 | 含义 |
|---|---|---|---|---|
| `0` | 0 | `OQR_OK` | 200 | 成功 |
| `2` | 2 | `OQR_ERR_PARAM` | 400 | 参数 / 用法错误（CLI/DLL：未 init、空参；HTTP：缺字段、未知引擎） |
| `4` | 4 | `OQR_ERR_ENGINE` | 500 | OCR 引擎启动失败 |
| `5` | 5 | `OQR_ERR_OCR` | 500 | OCR 识别失败 |
| `6` | 6 | `OQR_ERR_TRANSLATE` | 502（`/translate`） | 翻译失败——**识别 JSON 仍完整返回**，`translation_ok:false` + `translation_error` |
| `7` | 7 | `OQR_ERR_INPUT` | 400 | 输入读取失败（文件不存在 / 剪贴板为空） |
| — | 1 | — | 404 / 500 | CLI 未分类异常；HTTP 未知路由 / 内部错误（含处理线程异常，服务存活） |

**翻译失败降级约定**（三者一致）：翻译失败不丢弃识别结果——CLI/DLL 仍输出完整识别 JSON，HTTP 的 `/ocr*` 路由仍返回 200 + 识别数据（仅 `/translate` 单独路由返回 502）。

### 2.3 统一结果 JSON 字段

**OCR 类（CLI / `POST /ocr` / `POST /ocr_translate` / `ocr_qf_ocr_*`）**

| 字段 | 类型 | 说明 |
|---|---|---|
| `ok` | bool | 恒为 `true`（成功路径） |
| `input` | string | 输入描述（仅 CLI，如 `image:shot.png`） |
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

**翻译类（`POST /translate` / `ocr_qf_translate` / CLI `--text`）**

`ok` / `backend` / `original_text` / `translated_text` / `source_lang` / `target_lang` / `translate_ms`

### 2.4 引擎与并发模型

- OCR 引擎（tiny / paddle / ai / onnx）启动 0.3–10s（onnx 约 0.3s 冷启动，tiny 约 2–5s，paddle 约 3–10s），**非线程安全**：HTTP 与 DLL 均用 `std::mutex` 对 OCR 调用串行化；翻译 / 网络 I/O 并行。
- **数据竞争防护**：HTTP 与 DLL 的每次调用取 `g_cfg` 本地副本修改参数，不触碰全局配置，并发调用互不污染。
- **异常隔离**：HTTP 处理线程异常被 `try/catch` 捕获转 500 响应，服务进程存活（已验证）；DLL 通过错误码 + 互斥保护，但异常仍可能影响宿主。

---

## 3. 任务1：CLI 命令工具（`ocr_qf_cli.exe`）

### 3.1 设计定位与优缺点

独立于 GUI 的一次性命令行工具，只链接 `core + engines`（不加载 EUI-NEO / GLFW / OpenGL）。

| 好处 | 说明 |
|---|---|
| 进程隔离 | CLI 崩溃不拖垮 GUI，生命周期完全独立 |
| 轻量 | 可执行文件约 182 KB，启动快、占用小 |
| 易被调用 | `subprocess` / `CreateProcess` / `system()` 即可；输出单行 JSON，天然适配管道 |
| 无显示器依赖 | 只接受文件 / 剪贴板 / 文本输入，不需要 GUI 的交互式覆盖窗 |
| 退出码规范 | 0/2/4/5/6/7 精确表达失败原因 |
| 配置独立 | `--config` 可指向任意配置文件，不影响 GUI |

| 坏处 | 说明 |
|---|---|
| 引擎重复加载 | 每次调用重新 `start()`（tiny 约 2–5s，paddle 约 3–10s） |
| 无常驻 / 无并发 | 一次性进程，用完即 `stop()`；高并发需多实例 |
| 部署体积 | `build/` 需同时维护多个产物，共享同一份运行时依赖 |

### 3.2 用法

```bash
ocr_qf_cli.exe [输入] [选项]
```

**输入来源（四选一，必须提供其一）**

| 参数 | 说明 |
|---|---|
| `--image <file>` | PNG/BMP 图片文件（走 OCR） |
| `--clipboard-image` | 系统剪贴板中的图片（走 OCR） |
| `--text <string>` | 直接传入待翻译文本（跳过 OCR） |
| `--clipboard-text` | 系统剪贴板中的文字（跳过 OCR） |

**选项**

| 参数 | 说明 | 默认 |
|---|---|---|
| `--engine <tiny\|paddle\|ai\|onnx>` | OCR 引擎（`onnx` = 原生 C++ ONNX Runtime，无 Python 子进程） | 读 `config.ini` |
| `--backend <mymemory\|onlineapi\|localhttp\|llamacpp>` | 翻译后端 | 读 `config.ini` |
| `--source-lang <code>` | 源语言（如 `auto` / `en` / `zh-CN`） | 读 `config.ini` |
| `--target-lang <code>` | 目标语言 | 读 `config.ini` |
| `--no-translate` | 只做识别/原文，跳过翻译 | 否 |
| `--config <path>` | 指定配置文件 | `exe 目录/config.ini` |
| `--help` / `-h` | 显示帮助 | — |
| `--version` / `-v` | 显示版本 JSON | — |

**示例**

```bash
# 识别图片（paddle 引擎，不翻译）
./build/ocr_qf_cli.exe --image shot.png --engine paddle --no-translate

# 剪贴板图片 → 翻译成英文
./build/ocr_qf_cli.exe --clipboard-image --backend mymemory --target-lang en

# 纯文本翻译
./build/ocr_qf_cli.exe --text "你好世界" --backend mymemory --target-lang zh-CN

# 指定自定义配置文件
./build/ocr_qf_cli.exe --image shot.png --config D:/cfg.ini
```

> **注意**：`ocr_qf_cli.exe` 双击打开会闪退——这是**正常状态**：无参数时打印帮助并以 exit 2 退出，控制台窗口一闪而过。它只应在命令行 / 脚本中被调用。

### 3.3 输出与退出码

**stdout 仅一行 JSON**（引擎初始化日志走 stderr），可直接 `| jq` 或 `json.loads` 解析。字段见 §2.3。

| 退出码 | 含义 |
|---|---|
| `0` | 成功 |
| `1` | 未分类错误（异常） |
| `2` | 参数/用法错误（缺参数、未知参数、输入来源冲突） |
| `4` | OCR 引擎启动失败 |
| `5` | OCR 识别失败 |
| `6` | 翻译失败（识别成功但翻译失败；仍输出识别结果） |
| `7` | 输入读取失败（文件不存在 / 剪贴板为空） |

### 3.4 Python 调用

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

### 3.5 验证（已通过）

| 用例 | 预期 | 实际 |
|---|---|---|
| `--help` / `--version` | 帮助 / 版本 JSON | ✅ |
| 无输入 | exit 2 + 帮助 | ✅ |
| 未知参数 `--bogus` / 未知引擎 | exit 2 | ✅ |
| 双输入源（`--text` + `--clipboard-image`） | exit 2 | ✅ |
| 文件不存在 | exit 7 | ✅ |
| 真实截图 + paddle 引擎 | exit 0，JSON 可解析 | ✅ |
| stdout 纯度 | 单行纯 JSON，日志在 stderr | ✅ |
| 翻译失败（无外网） | exit 6 + `translation_error` 字段 | ✅ |

---

## 4. 任务2：HTTP API 服务（`ocr_qf_http.exe`）

### 4.1 设计定位与优缺点

独立于 GUI 的常驻 HTTP 服务，用 **Winsock 原生 socket** 手写轻量 RESTful 服务，**零外部依赖**（只链接 `ws2_32` + `winhttp`）。与 CLI 的核心区别：**引擎常驻热缓存 + 多线程并发**。

| 好处 | 说明 |
|---|---|
| 引擎热缓存 | 引擎只在首次请求时启动，之后复用，单次识别不再叠加初始化开销 |
| 真正并发 | 每连接一个线程；OCR 互斥串行，翻译 / 网络 I/O 完全并行 |
| 标准 HTTP 接口 | 任何语言 / 前端 / 手机 / 浏览器可调用（CORS `*` 已开放） |
| 进程隔离 | 与 GUI 完全独立 |
| 异常隔离 | 请求线程异常转 500 响应，**服务进程存活** |
| 数据竞争防护 | 每请求用 `g_cfg` 本地副本 |
| 零外部依赖 | 无第三方 HTTP 库，部署就是一个 exe |

| 局限 | 说明 |
|---|---|
| 引擎互斥串行 | OCR 本身不并行，高吞吐需多实例 / 多端口 |
| 需手动常驻 | 需手动启动（或挂 Windows 服务 / 计划任务），无守护重启 |
| 无鉴权 | 默认 `127.0.0.1`；`--bind 0.0.0.0` 暴露后无认证/限流，不要直接暴露公网 |
| 无 keep-alive | 短连接模式（对本项目的大图请求影响很小） |
| 无 TLS | 仅 HTTP 明文 |
| 请求体上限 32 MB | 超大图会解析失败 |
| 接收超时 30 s | 大 base64 上传慢于 30 s 会断开（实测 6 MB 正常） |
| 内存随请求累积 | 长时间高负载下内存高于 CLI 一次性模式 |
| 配置不热更新 | 改 `config.ini` 需重启（每请求可用 JSON 字段覆盖引擎/语言参数） |

### 4.2 启动与命令行

```bash
ocr_qf_http.exe [--port <n>] [--bind <ip>] [--config <path>]
```

| 参数 | 说明 | 默认 |
|---|---|---|
| `--port <n>` | 监听端口 | `config.ini` 的 `external.http.port`（缺省 `8080`） |
| `--bind <ip>` | 监听地址 | `config.ini` 的 `external.http.bind`（缺省 `127.0.0.1`，仅本机） |
| `--config <path>` | 配置文件 | `exe 目录/config.ini` |
| `--help` / `-h` | 显示帮助 | — |

> **端口/地址可在 GUI「外部入口」页修改**（`external.http.port` / `external.http.bind`），避免端口冲突；命令行 `--port` / `--bind` 显式传参时优先覆盖。改配置需重启服务。

启动成功输出：`OCR_qf HTTP API 已启动：http://<bind>:<port>` + 当前引擎/后端。退出码：`0` 帮助；`2` 参数错误；`1` socket 初始化失败或端口被占用。

### 4.3 路由

| 方法 | 路由 | 说明 |
|---|---|---|
| `GET` | `/health` | 健康检查 + 当前引擎/后端/翻译开关状态 |
| `POST` | `/ocr` | 图片 OCR（base64） |
| `POST` | `/translate` | 纯文本翻译 |
| `POST` | `/ocr_translate` | 图片 OCR + 翻译（组合） |
| `OPTIONS` | `*` | CORS 预检 |
| 其他 | — | `404 Not Found` |

### 4.4 请求体（JSON）

| 字段 | 适用路由 | 说明 | 默认 |
|---|---|---|---|
| `image_base64` | `/ocr`、`/ocr_translate` | base64 编码的 PNG/BMP（**必填**） | — |
| `text` | `/translate` | 待翻译文本（**必填**） | — |
| `engine` | `/ocr`、`/ocr_translate` | `tiny` \| `paddle` \| `ai` \| `onnx`（`onnx` = 原生 C++ ONNX Runtime） | 读 `config.ini` |
| `backend` | `/translate` | `mymemory` \| `onlineapi` \| `localhttp` \| `llamacpp` | 读 `config.ini` |
| `source_lang` | 全部 | 源语言 | 读 `config.ini` |
| `target_lang` | 全部 | 目标语言 | 读 `config.ini` |
| `translate` | `/ocr` | 是否附带翻译 | `false` |

> 每请求的字段只作用于**该请求的本地配置副本**，不改变服务全局配置。

**响应**（成功 200）：字段见 §2.3。`GET /health` 返回 `{"ok":true,"status":"ok","engine":"...","translate_backend":"...","translate_enabled":true}`。

**错误响应**

| 场景 | HTTP 状态 | 说明 |
|---|---|---|
| 缺 `image_base64` / `text`、解码失败、未知引擎/后端、body 不完整 | `400` | 请求本身有问题 |
| 未知路由 | `404` | — |
| 引擎启动失败 / OCR 失败 / 处理线程异常 | `500` | 服务进程存活 |
| `/ocr*` 翻译失败（识别成功） | `200` | 识别数据完整，`translation_ok:false` + `translation_error` |
| `/translate` 翻译失败 | `502` | 上游翻译服务失败 |

失败响应体均为 `{"ok":false,"error":"<原因>","error_code":<int>}`。

### 4.5 调用示例

```bash
# 健康检查
curl http://127.0.0.1:8080/health

# 图片 OCR（base64 从文件生成）
B64=$(base64 -w 0 shot.png)
curl -s -X POST http://127.0.0.1:8080/ocr \
  -H "Content-Type: application/json" \
  -d "{\"image_base64\":\"$B64\",\"engine\":\"paddle\"}"

# 纯文本翻译
curl -s -X POST http://127.0.0.1:8080/translate \
  -d '{"text":"你好世界","backend":"mymemory","target_lang":"en"}'

# OCR + 翻译
curl -s -X POST http://127.0.0.1:8080/ocr_translate \
  -d "{\"image_base64\":\"$B64\",\"target_lang\":\"en\"}"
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

r = post("http://127.0.0.1:8080/ocr", {"image_base64": b64, "engine": "paddle"})
print(r["original_text"], r["confidence"])
```

```js
// 浏览器 JS（CORS 已开放）
const r = await fetch("http://127.0.0.1:8080/health");
const j = await r.json();
```

### 4.6 验证（已通过）

| 用例 | 预期 | 实际 |
|---|---|---|
| `--help` / 未知参数 / 端口越界 | 帮助 / exit 2 | ✅ |
| `GET /health` | 200 + 引擎/后端状态 JSON | ✅ |
| `POST /ocr` 真实截图（paddle） | 200，识别块 + 置信度 | ✅ |
| `POST /ocr_translate` | 200，识别 + 翻译字段齐全 | ✅ |
| `POST /translate` 中文→英文 | 200 + `translated_text` | ✅ |
| 缺 `image_base64` / 未知引擎 / 未知路由 | 400 / 404 + `error_code` | ✅ |
| 翻译失败（无外网） | 200 + `translation_ok:false` + `translation_error` | ✅ |
| 6 MB 大图上传（文件传 body） | 200，完整识别（71 块，置信度 0.912） | ✅ |
| 并发 5 × `/health` | 全部 200，互不干扰 | ✅ |
| 请求处理线程抛异常 | 500 响应，**服务进程存活**并继续处理后续请求 | ✅ |

---

## 5. 任务3：DLL 动态链接库（`ocr_qf_api.dll`）

### 5.1 设计定位与优缺点

独立于 GUI 的动态链接库，复用 `core / engines`，导出**纯 C ABI**（`extern "C"` + `__declspec(dllexport)`）——C/C++/Python ctypes/C# P/Invoke/.NET/Java JNI 均可调用。

| 好处 | 说明 |
|---|---|
| 进程内调用，零 IPC 开销 | 无子进程 fork、无 HTTP 序列化/网络往返；热调用实测 0.06s |
| 引擎常驻在宿主进程 | `init` 后常驻，首次 OCR 2–10s，之后复用 |
| 跨语言 | C ABI 导出，任意语言可调用 |
| 宿主控制生命周期 | 宿主决定何时 `init` / `shutdown`，无需守护进程 / 端口管理 |
| 线程安全 | 引擎 + 配置互斥保护，每调用取配置本地副本 |
| 轻量 | DLL 约 182 KB，不携带 EUI-NEO/GUI 资源 |
| 错误码规范 | 0/2/4/5/6/7 + `ocr_qf_last_error()`；翻译失败仍返回识别 JSON（6） |

| 局限 | 说明 |
|---|---|
| 异常可能影响宿主 | 不如 CLI/HTTP 的进程隔离（已有互斥 + 错误码防护） |
| CRT 运行时依赖 | /MD 动态 CRT，部署需 `vcruntime140.dll` + `msvcp140.dll` 与宿主同目录或在 PATH |
| 引擎互斥串行 | 与 HTTP 相同：多线程并发 OCR 排队 |
| 宿主需管理 DLL 加载 | `LoadLibrary`/`GetProcAddress`（动态）或链接期导入；退出前建议 `ocr_qf_shutdown()` |
| 配置不热更新 | `init` 读取一次；修改后需 `shutdown` + `init` 重载 |
| 部署体积 | 四个产物 + 运行时依赖；DLL 场景要求它们与 DLL 同目录 |
| 无多实例隔离 | 单例语义，同一宿主共享一个引擎；多配置场景用 HTTP（多端口）或多进程 |
| 跨进程不可用 | 只在宿主进程内生效；跨进程调用回退到 HTTP |

### 5.2 接口（`dll/ocr_qf_api.hpp`）

**错误码宏**：`OQR_OK`(0) / `OQR_ERR_PARAM`(2) / `OQR_ERR_ENGINE`(4) / `OQR_ERR_OCR`(5) / `OQR_ERR_TRANSLATE`(6) / `OQR_ERR_INPUT`(7)。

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

// ── 翻译 ──
int  ocr_qf_translate(const char* text, const char* src_lang, const char* tgt_lang,
                      char* out, size_t out_size, size_t* out_len);
// 纯文本翻译；src/tgt 为 NULL/"" 时用配置默认。失败返回 6，详情见 ocr_qf_last_error()。

// ── 杂项 ──
int  ocr_qf_version(char* out, size_t out_size);
// 版本 JSON，如 {"tool":"ocr_qf_dll","version":"1.0.0"}。

const char* ocr_qf_last_error(void);
// 最近一次错误描述（UTF-8）。指针仅在下次调用前有效，需自行拷贝。
```

**返回值约定**（所有函数）：`0` 成功（out 有完整 JSON）；`2` 参数错误（未 init / 空指针 / 空缓冲区）；`4` 引擎启动失败；`5` OCR 识别失败；`6` 翻译失败（**识别 JSON 仍完整写入 out**）；`7` 输入读取失败。成功 JSON 字段见 §2.3。

### 5.3 使用示例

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

**Python（ctypes）**——注意：`WinDLL` 需绝对路径；字符串参数须传 `bytes`。

```python
import ctypes, json

dll = ctypes.WinDLL("ocr_qf_api.dll")   # 或绝对路径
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

### 5.4 配置要点

- `ocr_qf_init(nullptr)` 读 **DLL 目录**的 `config.ini`；可传任意路径重载。
- 相对路径按 DLL 目录解析——DLL 必须与 `runtime/python/`、`engines/`、`assets/models/` 同目录。
- 生命周期：`init` → 任意次 OCR/翻译 → `shutdown`；`shutdown` 后调用返回 2，可重新 `init`。
- 缓冲建议：识别 JSON 可能较大，out 缓冲区 ≥ 64 KB；`*out_len` 返回实际长度，超长截断。

### 5.5 构建与部署

```bash
cd build
ninja ocr_qf_api ocr_qf_dll_test
# 产物：build/ocr_qf_api.dll、build/ocr_qf_dll_test.exe
```

CMake 目标：`add_library(ocr_qf_api SHARED ...)`，与 CLI/HTTP 同样只含 `core + engines`。部署：`ocr_qf_api.dll` + `vcruntime140.dll` + `msvcp140.dll`（MSVC 14.51 运行时）与 `runtime/`、`engines/`、`assets/`、`config.ini` 同目录。

### 5.6 验证（已通过）

| 用例 | 预期 | 实际 |
|---|---|---|
| `LoadLibrary` + 7 个 `GetProcAddress` | 全部非空 | ✅ |
| 未 init 调用 OCR / 翻译 | 返回 2 + `last_error` 非空 | ✅ |
| `ocr_qf_version` | 0，含 `ocr_qf_dll` | ✅ |
| 空数据 / 空缓冲区 / 空文本 | 返回 2 | ✅ |
| 不存在的文件 | 返回 7 + 错误含文件名 | ✅ |
| 真实 PNG OCR（paddle） | 0，3 块，置信度 0.898，文本准确 | ✅ |
| 第二次 OCR（引擎热缓存） | 0，0.06s（首次 0.81s 含启动） | ✅ |
| `ocr_qf_ocr_image`（原始字节） | 0 | ✅ |
| 带翻译（沙箱无外网） | 返回 6，识别 JSON 完整 | ✅ |
| `ocr_qf_translate`（无外网） | 6 + `last_error` | ✅ |
| `shutdown` 后调用 | 返回 2；可重新 `init` → 0 | ✅ |
| Python `ctypes` 全流程 | init / ocr / translate / shutdown 正常 | ✅ |
| 损坏 BMP（头声明 2880054 ≠ 实际 2880046 字节） | 返回 5（PaddleOCR 301），宿主不崩溃 | ✅ |
| 验证宿主 `ocr_qf_dll_test.exe` | 23/23 PASS | ✅ |

---

## 6. 构建与部署汇总

### 6.1 构建

- 环境：MSVC 14.51.36231 + Ninja + cl.exe（Windows SDK 10.0.26100.0）；`cmake --build` 在 VS Insiders 2026 下有 MSBuild 问题，直接用 `ninja`。
- **必须显式传 `/MD /EHsc`**（CMake 4.4 未自动加）：GUI 链接 EUI-NEO 静态库否则报 `__imp_*` 未解析；在 Git Bash 下需 `MSYS2_ARG_CONV_EXCL="*"` 防止 `/MD` 被当路径转换。
- 目标：`OCR_qf`、`ocr_qf_cli`、`ocr_qf_http`、`ocr_qf_api`（SHARED）、`ocr_qf_dll_test`、`ocr_qf_bench`；CLI/HTTP/DLL/bench 均只链接 `core + engines`（不链接 EUI-NEO），外加 `winhttp` / `ws2_32`，onnx 引擎额外链接 `engines/onnx/runtime/opencv_world455.lib`（运行期依赖 `opencv_world455.dll`）。
- 常用构建命令（需先导出 MSVC/SDK 的 `PATH`/`INCLUDE`/`LIB`）：

```bash
cd build
MSYS2_ARG_CONV_EXCL="*" cmake -G Ninja -DCMAKE_CXX_FLAGS="/MD /EHsc" ..
ninja OCR_qf ocr_qf_cli ocr_qf_http ocr_qf_api ocr_qf_dll_test ocr_qf_bench
```

### 6.2 部署目录（`build/`）

```
build/
├── OCR_qf.exe          GUI（EUI-NEO）
├── ocr_qf_cli.exe      任务1：CLI
├── ocr_qf_http.exe     任务2：HTTP 服务
├── ocr_qf_api.dll      任务3：DLL
├── ocr_qf_dll_test.exe 验证宿主（可选）
├── ocr_qf_bench.exe    分段性能基准（可选，start/recognize/stop 三段计时）
├── config.ini          三者共用的配置
├── runtime/python/     内置 Python（tiny 引擎 PaddleOCR 后端）
├── engines/            OCR 引擎（tiny_worker / paddle / onnx）
├── onnxruntime.dll     Onnx 引擎动态库（+ opencv_world455.dll）
└── assets/models/      模型与字体（含 PP-OCRv6_tiny 的 det/rec.onnx）
```

- CLI / HTTP：`config.ini` 及上述运行时目录与 exe 同目录。
- DLL：额外需 `vcruntime140.dll` + `msvcp140.dll`（MSVC 14.51 运行时），且全部运行时目录与 DLL 同目录。
- Onnx 引擎：需 `engines/onnx/runtime/onnxruntime.dll` + `opencv_world455.dll`（或按 `onnx_runtime` 配置项指向）；`paths.onnx_model_dir` 需含 `det/det.onnx` 与 `rec/rec.onnx`。

### 6.3 已知注意事项

- `ocr_qf_cli.exe` 双击闪退属正常（无参数 → 帮助 + exit 2）。
- 翻译后端依赖外网（mymemory 等）；无外网时识别正常，翻译返回 6 / 502，识别 JSON 仍完整。
- `build/capture_phys_out.bmp` 的 BMP 头损坏（声明大小比实际多 8 字节），PaddleOCR 无法解码，验证时使用生成的 `build/dll_test.png`。
- 引擎互斥串行：CLI/HTTP/DLL 的 OCR 调用在同一实例上串行，高吞吐需多实例。
